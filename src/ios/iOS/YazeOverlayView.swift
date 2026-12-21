import SwiftUI
import UniformTypeIdentifiers
import UIKit
import Combine

private enum OverlayCommand: String {
  case showMenu = "show_menu"
  case openRom = "open_rom"
  case openProject = "open_project"
  case openAi = "open_ai"
  case openBuild = "open_build"
  case openFiles = "open_files"
  case openSettings = "open_settings"
  case showPanelBrowser = "show_panel_browser"
  case showCommandPalette = "show_command_palette"
  case showProjectManager = "show_project_manager"
  case showProjectFile = "show_project_file"
  case showProjectBrowser = "show_project_browser"
  case showOracleTools = "show_oracle_tools"
  case showRemoteDesktop = "show_remote_desktop"
  case hideOverlay = "hide_overlay"
  case showOverlay = "show_overlay"
}

private extension Notification.Name {
  static let yazeOverlayCommand = Notification.Name("yaze.overlay.command")
  static let yazeEditorState = Notification.Name("yaze.state.editor")
}

private enum OverlayCommandPayload {
  static let key = "command"
}

private struct OverlayDungeonRoom: Identifiable, Equatable {
  let roomID: Int
  let name: String
  let isCurrent: Bool

  var id: Int { roomID }
}

@objc(YazeOverlayHostingController)
final class YazeOverlayHostingController: UIHostingController<YazeOverlayView> {
  @objc init() {
    let store = YazeSharedServices.shared.settingsStore
    let buildStore = RemoteBuildStore()
    super.init(rootView: YazeOverlayView(settingsStore: store, buildStore: buildStore))
    view.backgroundColor = .clear
    view.isOpaque = false
  }

  @objc required dynamic init?(coder aDecoder: NSCoder) {
    let store = YazeSharedServices.shared.settingsStore
    let buildStore = RemoteBuildStore()
    super.init(coder: aDecoder)
    rootView = YazeOverlayView(settingsStore: store, buildStore: buildStore)
    view.backgroundColor = .clear
    view.isOpaque = false
  }
}

struct YazeOverlayView: View {
  private enum OverlaySheetTarget {
    case settings
    case aiPanel
    case buildPanel
    case filesystemPanel
    case romPicker
    case projectPicker
    case exportPicker
    case mainMenu
    case projectBrowser
    case oracleTools
    case remoteDesktop
    case pencilRemote
    case proposals, reviews, worldAtlas, romInspector
  }

  @Environment(\.horizontalSizeClass) private var horizontalSizeClass

  @ObservedObject var settingsStore: YazeSettingsStore
  @ObservedObject var buildStore: RemoteBuildStore
  @ObservedObject private var sharedServices = YazeSharedServices.shared
  @ObservedObject private var desktopAPIClient = YazeSharedServices.shared.apiClient

  @StateObject private var documentManager = YazeDocumentManager()
  @State private var showSettings = false
  @State private var showAiPanel = false
  @State private var showBuildPanel = false
  @State private var showFilesystemPanel = false
  @State private var showRomPicker = false
  @State private var showProjectPicker = false
  @State private var showExportPicker = false
  @State private var showProjectBrowser = false
  @State private var showOracleTools = false
  @State private var showRemoteDesktop = false
  @State private var showPencilRemote = false
  @State private var showWorldEditor = false
  @State private var didOpenTabletWorld = false
  @State private var classic = false
  @State private var initialEditor: String?
  @AppStorage("Yaze.Tablet.resume") private var resumeLocal = true
  private var projectHome: Bool {
    UIDevice.current.userInterfaceIdiom == .pad && !classic && !canSave
  }

  private func openLocal(_ editor:String?) {
    initialEditor = editor
    resumeLocal = true
    showWorldEditor = true
  }
  @State private var showProposals = false
  @State private var showReviews = false
  @State private var showWorldAtlas = false
  @State private var showRomInspector = false
  @State private var sheetBadgeCount = 0
  @State private var exportURL: URL?
  @State private var showMainMenu = false
  @State private var overlayHeight: CGFloat = 0
  @State private var lastPublishedOverlayInset: CGFloat = -1
  @State private var canvasFocused = false
  @State private var showInspector = false
  @State private var canvasContext: [String: NSNumber] = [:]
  @State private var canvasError: String?
  @State private var showDungeonSidebar = false
  @State private var dungeonRoomFilter = ""
  @State private var dungeonRooms: [OverlayDungeonRoom] = []
  @State private var selectedDungeonRoomID: Int?

  // Reactive editor state from C++ via NSNotification
  @State private var canUndo = false
  @State private var canRedo = false
  @State private var canSave = false
  @State private var isDirty = false
  @State private var currentEditorType: String = ""
  @State private var romTitle: String = ""
  private let roomRefreshTicker = Timer.publish(every: 1.0, on: .main, in: .common).autoconnect()

  var body: some View {
    GeometryReader { proxy in
      let topPadding = max(14, proxy.safeAreaInsets.top + 10)
      let bottomPadding = max(8, proxy.safeAreaInsets.bottom + 4)

      ZStack(alignment: .topLeading) {
        Color.clear.allowsHitTesting(false)
        if projectHome {
          TabletProjectHome(open:openLocal,projects:openProjectBrowser,projectFile:openProjectPicker,
            rom:openRomPicker,classic:{ classic = true },remote:openPencilRemote,
            connection:openRemoteDesktop,settings:openSettings)
        } else {
        VStack(spacing: 12) {
          Group {
            if canvasFocused { canvasBar }
            else {
              ViewThatFits(in: .horizontal) {
                topBar().fixedSize(horizontal: true, vertical: false)
                HStack(spacing: 4) {
                  mainMenuButton(controlSize: 44)
                  editorPicker(controlSize: 44)
                  if UIDevice.current.userInterfaceIdiom == .pad {
                    projectShortcut
                  }
                  Spacer(minLength: 0)
                  if supportsFocus { focusButton }
                }
                .padding(.horizontal, 6)
                .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
              }
            }
          }
            .background(
              GeometryReader { barProxy in
                Color.clear.preference(
                  key: OverlayTopInsetKey.self,
                  value: barProxy.frame(in: .global).maxY
                )
              }
            )
          if canvasFocused && currentEditorType == "Palette" {
            TabletPaletteView()
          } else {
            Spacer()
          }
        }
        .padding(.top, topPadding)
        .padding(.horizontal, 16)

        if !canvasFocused && isDungeonEditor && showDungeonSidebar {
          dungeonRoomSidebar(topPadding: topPadding, availableHeight: proxy.size.height)
            .transition(.move(edge: .leading).combined(with: .opacity))
        }

        if !canvasFocused && shouldShowSyncStatusStrip {
          VStack {
            Spacer()
            syncStatusStrip()
              .padding(.horizontal, 16)
              .padding(.bottom, bottomPadding)
          }
        }
        }
      }
      .ignoresSafeArea(edges: projectHome ? [] : .top)
    }
    .task {
      guard UIDevice.current.userInterfaceIdiom == .pad else { return }
      guard TabletWorldPage.installed, !didOpenTabletWorld,
            resumeLocal, (TabletResume.read() != nil ||
              UserDefaults.standard.object(forKey:"Yaze.PencilRemote.area") != nil ||
              ProcessInfo.processInfo.environment["YAZE_OPEN_TABLET_WORLD"] == "1") else { return }
      didOpenTabletWorld = true
      do { try await Task.sleep(for: .milliseconds(500)) } catch { return }
      guard projectHome, !showWorldEditor, !showRemoteDesktop, !showMainMenu, !showSettings, !showProjectPicker, !showRomPicker,
            !showProjectBrowser, !showPencilRemote, !canvasFocused else { return }
      showWorldEditor = true
    }
    .onPreferenceChange(OverlayTopInsetKey.self) { value in
      overlayHeight = max(0, value.rounded())
      publishOverlayTopInsetIfNeeded()
    }
    .onAppear {
      sharedServices.startIfNeeded()
      YazeIOSBridge.setTouchScale(settingsStore.settings.mobile.touchScale)
      documentManager.startMonitoring()
      refreshDungeonRoomsIfNeeded(force: true)
      publishOverlayTopInsetIfNeeded(force: true)
    }
    .onChange(of: settingsStore.settings.mobile.touchScale) { _, scale in
      YazeIOSBridge.setTouchScale(scale)
    }
    .onReceive(NotificationCenter.default.publisher(for: .yazeEditorState)) { notification in
      guard let info = notification.userInfo else { return }
      canUndo = (info["canUndo"] as? Bool) ?? false
      canRedo = (info["canRedo"] as? Bool) ?? false
      canSave = (info["canSave"] as? Bool) ?? false
      isDirty = (info["isDirty"] as? Bool) ?? false
      if canvasFocused && (!canSave || !YazeIOSBridge.tabletCanvasActive()) {
        leaveFocus()
      }
      currentEditorType = (info["editorType"] as? String) ?? ""
      romTitle = (info["romTitle"] as? String) ?? ""
      refreshDungeonRoomsIfNeeded()
    }
    .sheet(isPresented: $showInspector, onDismiss: {
      canvasContext = YazeIOSBridge.tabletContext()
    }) {
      TabletInspector(dungeon: isDungeonEditor, graphics: currentEditorType == "Graphics",
                      rooms: dungeonRooms, context: canvasContext)
        .presentationDetents([.medium, .large])
    }
    .alert("Canvas editing", isPresented: Binding(
      get: { canvasError != nil }, set: { if !$0 { canvasError = nil } }
    )) {
      Button("OK", role: .cancel) {}
    } message: {
      Text(canvasError ?? "")
    }
    .onReceive(roomRefreshTicker) { _ in
      if canvasFocused && !showInspector {
        if YazeIOSBridge.tabletCanvasActive() { canvasContext = YazeIOSBridge.tabletContext() }
        else { leaveFocus() }
      }
      refreshDungeonRoomsIfNeeded()
    }
    .onReceive(NotificationCenter.default.publisher(for: .yazeOverlayCommand)) { notification in
      guard let payload = notification.userInfo?[OverlayCommandPayload.key] as? String,
            let command = OverlayCommand(rawValue: payload) else {
        return
      }
      handleOverlayCommand(command)
    }
    .sheet(isPresented: $showSettings) {
      SettingsView(settingsStore: settingsStore)
    }
    .sheet(isPresented: $showAiPanel) {
      AiHostsView(settingsStore: settingsStore)
    }
    .sheet(isPresented: $showBuildPanel) {
      BuildQueueView(settingsStore: settingsStore, buildStore: buildStore)
    }
    .sheet(isPresented: $showFilesystemPanel) {
      FilesystemSettingsView(settingsStore: settingsStore,
                             openRomPicker: { presentSheet(.romPicker) },
                             openProjectPicker: { presentSheet(.projectPicker) },
                             presentExportPicker: { url in
                               exportURL = url
                               presentSheet(.exportPicker)
                             })
    }
    .sheet(isPresented: $showMainMenu) {
      OverlayMainMenuView(settingsStore: settingsStore,
                          buildStore: buildStore,
                          openRomPicker: openRomPicker,
                          openProjectPicker: openProjectPicker,
                          openProjectBrowser: openProjectBrowser,
                          openOracleTools: openOracleTools,
                          openPencilRemote: openPencilRemote,
                          openAiPanel: openAiPanel,
                          openBuildPanel: openBuildPanel,
                          openFilesPanel: openFilesPanel,
                          openSettings: openSettings,
                          openPanelBrowser: { YazeIOSBridge.showPanelBrowser() },
                          openCommandPalette: { YazeIOSBridge.showCommandPalette() },
                          openProjectManager: { YazeIOSBridge.showProjectManagement() },
                          openProjectFile: { YazeIOSBridge.showProjectFileEditor() })
        .presentationDetents([.medium, .large])
        .presentationDragIndicator(.visible)
    }
    .sheet(isPresented: $showRomPicker) {
      DocumentPicker(contentTypes: [UTType(filenameExtension: "sfc") ?? .data,
                                   UTType(filenameExtension: "smc") ?? .data]) { url in
        if let imported = YazeFileImportService.importRom(from: url) {
          settingsStore.updateCurrentRomPath(imported.path)
          YazeIOSBridge.loadRom(atPath: imported.path)
        } else {
          settingsStore.statusMessage = "Failed to import ROM"
        }
      }
    }
    .sheet(isPresented: $showProjectPicker) {
      DocumentPicker(
        // Files app sometimes exposes package directories as folders in the picker.
        // Accept `.folder` as a fallback and validate by contents in the open service.
        contentTypes: [.yazeProject, .folder],
        asCopy: false
      ) { url in
        do {
          try YazeProjectOpenService.openBundle(at: url, settingsStore: settingsStore)
        } catch {
          settingsStore.statusMessage = "Open failed: \(error.localizedDescription)"
        }
      }
    }
    .sheet(isPresented: $showExportPicker) {
      if let exportURL = exportURL {
        ExportPicker(url: exportURL)
      } else {
        Text("Nothing to export")
          .padding()
      }
    }
    .sheet(isPresented: $showProjectBrowser) {
      NavigationStack {
        ProjectBrowserView(documentManager: documentManager, settingsStore: settingsStore, desktopClient: desktopAPIClient)
      }
      .presentationDetents([.medium, .large])
      .presentationDragIndicator(.visible)
    }
    .sheet(isPresented: $showOracleTools) {
      OracleToolsTab(settingsStore: settingsStore, apiClient: desktopAPIClient)
        .presentationDetents([.medium, .large])
        .presentationDragIndicator(.visible)
    }
    .fullScreenCover(isPresented: $showWorldEditor, onDismiss: {
      resumeLocal = false
      initialEditor = nil
    }) {
      TabletWorldEditor(initialEditor:initialEditor)
    }
    .fullScreenCover(isPresented: $showPencilRemote) {
      YazePencilWorkspace(desktopClient: desktopAPIClient, settingsStore: settingsStore)
    }
    .sheet(isPresented: $showRemoteDesktop) {
      DesktopConnectionView(
        apiClient: desktopAPIClient,
        discovery: sharedServices.discovery,
        settingsStore: settingsStore,
        autoConnector: sharedServices.autoConnector
      )
      .presentationDetents([.medium, .large])
      .presentationDragIndicator(.visible)
    }
    .sheet(isPresented: $showProposals) {
      UnifiedReviewDeckView(
        apiClient: desktopAPIClient,
        waitingCount: $sheetBadgeCount,
        routeKind: sharedServices.autoConnector.activeRoute,
        isProbing: sharedServices.autoConnector.isProbing,
        onReconnect: { sharedServices.reconnectNow() },
        onOpenConnect: { presentSheet(.remoteDesktop) }
      )
      .presentationDetents([.medium, .large])
      .presentationDragIndicator(.visible)
    }
    .sheet(isPresented: $showReviews) {
      ReviewBoardsView(
        apiClient: desktopAPIClient,
        waitingCount: $sheetBadgeCount,
        routeKind: sharedServices.autoConnector.activeRoute,
        isProbing: sharedServices.autoConnector.isProbing,
        onReconnect: { sharedServices.reconnectNow() },
        onOpenConnect: { presentSheet(.remoteDesktop) }
      )
      .presentationDetents([.medium, .large])
      .presentationDragIndicator(.visible)
    }
    .sheet(isPresented: $showWorldAtlas) {
      NavigationStack {
        WorldAtlasBrowserView(apiClient: desktopAPIClient)
          .toolbar {
            ToolbarItem(placement: .confirmationAction) {
              Button("Done") { showWorldAtlas = false }
            }
          }
      }
      .presentationDetents([.medium, .large])
      .presentationDragIndicator(.visible)
    }
    .sheet(isPresented: $showRomInspector) {
      NavigationStack {
        RomInspectorView(
          apiClient: desktopAPIClient,
          onOpenConnect: { presentSheet(.remoteDesktop) }
        )
        .toolbar {
          ToolbarItem(placement: .topBarLeading) {
            Button("Done") { showRomInspector = false }
          }
        }
      }
      .presentationDetents([.medium, .large])
      .presentationDragIndicator(.visible)
    }
  }

  private let editingModes = ["Overworld", "Dungeon", "Graphics", "Palette"]

  private var supportsFocus: Bool {
    UIDevice.current.userInterfaceIdiom == .pad && canSave &&
      editingModes.contains(currentEditorType)
  }

  private var focusButton: some View {
    OverlayGlyphButton(systemImage: "arrow.up.left.and.arrow.down.right",
                       iconSize: 18, controlSize: 44, action: enterFocus)
      .accessibilityLabel("Focus " + currentEditorType + " canvas")
  }

  private func enterFocus() {
    guard YazeIOSBridge.beginTabletCanvas() else {
      canvasError = "Open an editable document and wait for assets to load. Finish any floating paste, annotation, popped-out canvas, event edit, or palette audition."
      return
    }
    showDungeonSidebar = false
    canvasContext = YazeIOSBridge.tabletContext()
    canvasFocused = true
    refreshDungeonRoomsIfNeeded(force: true)
  }

  private func leaveFocus() {
    YazeIOSBridge.endTabletCanvas()
    showInspector = false
    canvasFocused = false
  }

  private func saveCanvas() {
    canvasError = YazeIOSBridge.saveTabletSession()
  }

  private var canvasLabel: String {
    let target = canvasContext["target"]?.intValue ?? 0
    let tool = canvasContext["tool"]?.intValue ?? -1
    if currentEditorType == "Graphics" {
      if (canvasContext["scratch"]?.uint64Value ?? 0) != 0 {
        return YazeIOSBridge.tabletSourceLabel() + String(format: " · Ink %X", tool)
      }
      return String(format: "Sheet %02X · Ink %X", target, tool)
    }
    let place = String(format: isDungeonEditor ? "Room %03X" : "Map %02X", target)
    if tool < 0 { return place }
    return place + String(format: isDungeonEditor ? " · Object %03X" : " · Tile %03X", tool)
  }

  private var canvasBar: some View {
    HStack(spacing: 4) {
      Menu {
        ForEach(editingModes.filter { $0 != currentEditorType }, id: \.self) { destination in
          Button {
            leaveFocus()
            YazeIOSBridge.switchToEditor(destination)
            if YazeIOSBridge.currentEditorType() == destination {
              currentEditorType = destination
              enterFocus()
            }
          } label: {
            Label(destination, systemImage: editorIcon(for: destination))
          }
        }
        Button("Mac Remote", systemImage: "applepencil") { openPencilRemote() }
        Button("Full workspace", systemImage: "rectangle.expand.vertical") { leaveFocus() }
      } label: {
        Image(systemName: editorIcon(for: currentEditorType)).frame(width: 44, height: 44)
      }
      .accessibilityLabel("Editing modes and full workspace")

      if currentEditorType == "Palette" {
        Text("Palette").font(.headline).lineLimit(1)
      } else {
        Button {
          YazeIOSBridge.finishTabletGesture()
          canvasContext = YazeIOSBridge.tabletContext()
          if isDungeonEditor { refreshDungeonRoomsIfNeeded(force: true) }
          showInspector = true
        } label: {
          ViewThatFits(in: .horizontal) {
            Label(canvasLabel, systemImage: "slider.horizontal.3").fixedSize()
            Image(systemName: "slider.horizontal.3")
          }
          .frame(minWidth: 44, minHeight: 44)
        }
        .accessibilityLabel("Inspect " + canvasLabel)
      }
      Spacer(minLength: 0)
      OverlayGlyphButton(systemImage: "arrow.uturn.backward", iconSize: 18, controlSize: 44) {
        YazeIOSBridge.undo()
      }.disabled(!canUndo).accessibilityLabel("Undo")
      OverlayGlyphButton(systemImage: "arrow.uturn.forward", iconSize: 18, controlSize: 44) {
        YazeIOSBridge.redo()
      }.disabled(!canRedo).accessibilityLabel("Redo")
      OverlayGlyphButton(systemImage: isDirty ? "square.and.arrow.down.fill" : "square.and.arrow.down",
                         iconSize: 18, controlSize: 44, action: saveCanvas)
        .disabled(!canSave)
        .accessibilityLabel("Save session")
        .accessibilityValue(isDirty ? "Unsaved changes" : "No pending changes")
    }
    .padding(.horizontal, 6)
    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
  }

  private func topBar() -> some View {
    let isCompact = horizontalSizeClass == .compact
    let controlSize: CGFloat = settingsStore.settings.mobile.largeTouchTargets ? 46 : 44

    return HStack(spacing: isCompact ? 6 : 8) {
      mainMenuButton(controlSize: controlSize)

      Button {
        triggerSelectionHaptic()
        YazeWorkspaceSwitcher.openCompanion()
      } label: {
        HStack(spacing: 4) {
          Image(systemName: "square.grid.2x2")
            .font(.system(size: 14, weight: .semibold))
          if !isCompact {
            Text("Hub")
              .font(.caption.weight(.semibold))
          }
        }
        .padding(.horizontal, isCompact ? 7 : 9)
        .frame(height: max(30, controlSize - 6))
        .background(Color.accentColor.opacity(0.18))
        .clipShape(Capsule())
      }
      .buttonStyle(.plain)
      .accessibilityLabel("Switch to SwiftUI Workspace")

      if isDungeonEditor || !isCompact {
        OverlayGlyphButton(systemImage: "sidebar.left", iconSize: 18, controlSize: controlSize) {
          triggerSelectionHaptic()
          withAnimation(.easeInOut(duration: 0.2)) {
            showDungeonSidebar.toggle()
          }
        }
        .opacity(isDungeonEditor ? 1.0 : 0.35)
        .disabled(!isDungeonEditor)
        .accessibilityLabel(showDungeonSidebar ? "Hide dungeon room sidebar" :
                            "Show dungeon room sidebar")
      }

      // Center: Editor picker
      editorPicker(controlSize: controlSize)
      if supportsFocus { focusButton }

      if UIDevice.current.userInterfaceIdiom == .pad {
        projectShortcut
      }

      if UIDevice.current.userInterfaceIdiom != .pad && desktopAPIClient.isConnected {
        Button {
          openRemoteDesktop()
        } label: {
          HStack(spacing: 4) {
            Circle()
              .fill(.green)
              .frame(width: 6, height: 6)
            Text("Desktop")
              .font(.caption2.weight(.medium))
          }
          .padding(.horizontal, 8)
          .padding(.vertical, 4)
          .background(.green.opacity(0.15))
          .clipShape(Capsule())
        }
        .buttonStyle(.plain)
      }

      Spacer(minLength: 4)

      if !isCompact {
        OverlayGlyphButton(systemImage: "rectangle.stack", iconSize: 16, controlSize: controlSize) {
          triggerSelectionHaptic()
          YazeIOSBridge.showPanelBrowser()
        }
        .accessibilityLabel("Open panel browser")

        OverlayGlyphButton(systemImage: "command", iconSize: 16, controlSize: controlSize) {
          triggerSelectionHaptic()
          YazeIOSBridge.showCommandPalette()
        }
        .accessibilityLabel("Open command palette")
      }

      // Trailing: Undo / Redo / Save
      OverlayGlyphButton(systemImage: "arrow.uturn.backward",
                         iconSize: 18, controlSize: controlSize) {
        triggerSelectionHaptic()
        YazeIOSBridge.undo()
      }
      .opacity(canUndo ? 1.0 : 0.35)
      .disabled(!canUndo)
      .accessibilityLabel("Undo")

      if !isCompact {
        OverlayGlyphButton(systemImage: "arrow.uturn.forward",
                           iconSize: 18, controlSize: controlSize) {
          triggerSelectionHaptic()
          YazeIOSBridge.redo()
        }
        .opacity(canRedo ? 1.0 : 0.35)
        .disabled(!canRedo)
        .accessibilityLabel("Redo")
      }

      OverlayGlyphButton(
        systemImage: isDirty ? "square.and.arrow.down.fill" : "square.and.arrow.down",
        iconSize: 18, controlSize: controlSize
      ) {
        triggerSelectionHaptic()
        YazeIOSBridge.saveRom()
      }
      .opacity(canSave ? 1.0 : 0.35)
      .disabled(!canSave)
      .accessibilityLabel("Save ROM")
    }
    .padding(.vertical, 2)
    .padding(.horizontal, 8)
    .background(.thinMaterial)
    .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
    .overlay(
      RoundedRectangle(cornerRadius: 12, style: .continuous)
        .stroke(Color.white.opacity(0.15))
    )
  }

  private var isDungeonEditor: Bool {
    currentEditorType == "Dungeon"
  }

  private var shouldShowSyncStatusStrip: Bool {
    settingsStore.settings.mobile.showStatusPills
  }

  private var filteredDungeonRooms: [OverlayDungeonRoom] {
    let query = dungeonRoomFilter.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !query.isEmpty else { return dungeonRooms }

    let loweredQuery = query.lowercased()
    return dungeonRooms.filter { room in
      if room.name.lowercased().contains(loweredQuery) {
        return true
      }
      let hexID = String(format: "%03X", room.roomID).lowercased()
      return hexID.contains(loweredQuery)
    }
  }

  private func mainMenuButton(controlSize: CGFloat) -> some View {
    Menu {
      Section("Open") {
        Button {
          openRomPicker()
        } label: {
          Label("Open ROM…", systemImage: "folder")
        }
        Button {
          openProjectPicker()
        } label: {
          Label("Open Project…", systemImage: "folder.badge.person.crop")
        }
        Button {
          openProjectBrowser()
        } label: {
          Label("Projects", systemImage: "folder.badge.gearshape")
        }
      }

      Section("Workspace") {
        if isDungeonEditor {
          Button(showDungeonSidebar ? "Hide Room Sidebar" : "Show Room Sidebar") {
            triggerSelectionHaptic()
            withAnimation(.easeInOut(duration: 0.2)) {
              showDungeonSidebar.toggle()
            }
          }
        }
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.showPanelBrowser()
        } label: {
          Label("Panel Browser", systemImage: "rectangle.stack")
        }
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.showCommandPalette()
        } label: {
          Label("Command Palette", systemImage: "command")
        }
      }

      Section("SwiftUI Workspace") {
        Button {
          triggerSelectionHaptic()
          YazeWorkspaceSwitcher.openCompanion()
        } label: {
          Label("Switch to SwiftUI Hub", systemImage: "square.grid.2x2")
        }
        Button {
          presentSheet(.proposals)
        } label: {
          Label("Proposals Inbox", systemImage: "tray.full")
        }
        Button {
          presentSheet(.reviews)
        } label: {
          Label("Review Boards", systemImage: "checklist.checked")
        }
        Button {
          presentSheet(.romInspector)
        } label: {
          Label("ROM Inspector", systemImage: "square.grid.3x3.fill")
        }
        Button {
          presentSheet(.worldAtlas)
        } label: {
          Label("World Atlas", systemImage: "map.fill")
        }
      }

      Section("Tools") {
        if UIDevice.current.userInterfaceIdiom == .pad {
          Button("Mac Remote", systemImage: "applepencil") { openPencilRemote() }
        }
        Button {
          openOracleTools()
        } label: {
          Label("Oracle Tools", systemImage: "wand.and.stars")
        }
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.redo()
        } label: {
          Label("Redo", systemImage: "arrow.uturn.forward")
        }
        .disabled(!canRedo)
        Button {
          openAiPanel()
        } label: {
          Label("AI Hosts", systemImage: "sparkles")
        }
        Button {
          openBuildPanel()
        } label: {
          Label("Remote Build", systemImage: "hammer")
        }
        if UIDevice.current.userInterfaceIdiom != .pad {
          Button("Desktop Remote", systemImage: "desktopcomputer") { openRemoteDesktop() }
        }
        Button {
          openFilesPanel()
        } label: {
          Label("Files", systemImage: "doc.on.doc")
        }
      }

      Section("Project") {
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.showProjectManagement()
        } label: {
          Label("Project Manager", systemImage: "slider.horizontal.3")
        }
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.showProjectFileEditor()
        } label: {
          Label("Project File", systemImage: "doc.text")
        }
      }

      Section {
        Button {
          openSettings()
        } label: {
          Label("Settings", systemImage: "gearshape")
        }
      }
    } label: {
      Image(systemName: "line.3.horizontal")
        .font(.system(size: 20, weight: .semibold))
        .frame(width: controlSize, height: controlSize)
    }
    .menuOrder(.fixed)
    .accessibilityLabel("Open main menu")
  }

  private func dungeonRoomSidebar(topPadding: CGFloat, availableHeight: CGFloat) -> some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Label("Dungeon Rooms", systemImage: "building.columns")
          .font(.subheadline.weight(.semibold))
        Spacer()
        Text("\(filteredDungeonRooms.count)")
          .font(.caption.monospacedDigit())
          .foregroundStyle(.secondary)
        Button {
          withAnimation(.easeInOut(duration: 0.2)) { showDungeonSidebar = false }
        } label: {
          Image(systemName: "xmark").frame(minWidth: 44, minHeight: 44)
        }
        .accessibilityLabel("Close room sidebar")
      }

      TextField("Filter rooms (ID or name)", text: $dungeonRoomFilter)
        .textFieldStyle(.roundedBorder)
        .textInputAutocapitalization(.never)
        .autocorrectionDisabled()

      ScrollView {
        LazyVStack(spacing: 6) {
          if filteredDungeonRooms.isEmpty {
            Text(dungeonRooms.isEmpty ? "Open a dungeon room to review it here." : "No matching rooms.")
              .foregroundStyle(.secondary)
              .frame(maxWidth: .infinity, minHeight: 44)
          }
          ForEach(filteredDungeonRooms) { room in
            let isSelected = room.roomID == selectedDungeonRoomID || room.isCurrent
            Button {
              focusDungeonRoom(room.roomID)
            } label: {
              HStack(spacing: 8) {
                Text(String(format: "%03X", room.roomID))
                  .font(.caption.monospacedDigit())
                  .foregroundStyle(.secondary)
                Text(room.name)
                  .font(.subheadline)
                  .lineLimit(2)
                Spacer()
                if isSelected {
                  Image(systemName: "checkmark.circle.fill")
                    .foregroundStyle(.green)
                }
              }
              .padding(.vertical, 6)
              .padding(.horizontal, 8)
              .frame(maxWidth: .infinity, minHeight: 44, alignment: .leading)
              .background(
                RoundedRectangle(cornerRadius: 8)
                  .fill(isSelected ? Color.accentColor.opacity(0.18) : Color.clear)
              )
            }
            .buttonStyle(.plain)
            .accessibilityLabel(String(format: "Room %03X, %@", room.roomID, room.name))
            .accessibilityAddTraits(isSelected ? .isSelected : [])
          }
        }
        .frame(maxWidth: .infinity)
      }
      .frame(maxHeight: max(80, min(360, availableHeight - topPadding - 240)))

      HStack(spacing: 8) {
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.showPanelBrowser()
        } label: {
          Label("Panels", systemImage: "rectangle.grid.2x2")
        }
        .buttonStyle(.bordered)

        Button {
          openOracleTools()
        } label: {
          Label("Oracle", systemImage: "wand.and.stars")
        }
        .buttonStyle(.bordered)
      }
    }
    .padding(12)
    .frame(width: 280)
    .background(.ultraThinMaterial)
    .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
    .overlay(
      RoundedRectangle(cornerRadius: 14, style: .continuous)
        .stroke(Color.white.opacity(0.18))
    )
    .padding(.top, topPadding + 52)
    .padding(.leading, 16)
  }

  private func syncStatusStrip() -> some View {
    let projectPath = settingsStore.settings.general.lastProjectPath
    let projectLabel = projectPath.isEmpty ? "No project" :
      URL(fileURLWithPath: projectPath).lastPathComponent
    let syncEnabled = settingsStore.settings.filesystem.useIcloudSync
    let cloudLabel: String = {
      if !syncEnabled { return "Sync Off" }
      return documentManager.isICloudAvailable ? "iCloud Sync" : "iCloud Unavailable"
    }()
    let statusValue = settingsStore.statusMessage.isEmpty ? "Ready" : settingsStore.statusMessage
    let roomLabel = YazeIOSBridge.currentRoomStatus() ?? "No room"

    return HStack(spacing: 10) {
      Label(cloudLabel, systemImage: syncEnabled ? "icloud" : "icloud.slash")
        .font(.caption)
      Divider()
      Label(projectLabel, systemImage: "folder")
        .font(.caption)
      Divider()
      Label(roomLabel, systemImage: "square.grid.3x3")
        .font(.caption)
      Divider()
      Text(statusValue)
        .font(.caption)
        .lineLimit(1)
      Spacer(minLength: 0)
      if isDirty {
        Label("Unsaved", systemImage: "circle.fill")
          .font(.caption.weight(.semibold))
          .foregroundStyle(.orange)
      }
    }
    .padding(.vertical, 4)
    .padding(.horizontal, 8)
    .background(.thinMaterial)
    .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
    .overlay(
      RoundedRectangle(cornerRadius: 10, style: .continuous)
        .stroke(Color.white.opacity(0.15))
    )
  }

  private func editorPicker(controlSize: CGFloat) -> some View {
    let editors = YazeIOSBridge.availableEditorTypes()
    let label = currentEditorType.isEmpty
      ? (romTitle.isEmpty ? "Yaze" : romTitle)
      : currentEditorType

    return Menu {
      if supportsFocus {
        Button("Focus canvas", systemImage: "arrow.up.left.and.arrow.down.right") { enterFocus() }
        Divider()
      }
      ForEach(editors, id: \.self) { editor in
        Button {
          triggerSelectionHaptic()
          YazeIOSBridge.switchToEditor(editor)
        } label: {
          Label(editor, systemImage: editorIcon(for: editor))
        }
        .disabled(editor == currentEditorType)
      }
      Divider()
      Button {
        triggerSelectionHaptic()
        presentSheet(.romPicker)
      } label: {
        Label("Open ROM...", systemImage: "folder")
      }
    } label: {
      HStack(spacing: 4) {
        Text(label)
          .font(.subheadline.weight(.semibold))
          .lineLimit(1)
        Image(systemName: "chevron.up.chevron.down")
          .font(.system(size: 10, weight: .bold))
      }
      .frame(height: controlSize)
      .padding(.horizontal, 8)
    }
  }

  private func editorIcon(for name: String) -> String {
    switch name {
    case "Overworld": return "map"
    case "Dungeon": return "building.columns"
    case "Graphics": return "paintbrush"
    case "Palette": return "paintpalette"
    case "Music": return "music.note"
    case "Sprite": return "figure.walk"
    case "Screen": return "display"
    case "Message": return "text.bubble"
    case "Assembly": return "chevron.left.forwardslash.chevron.right"
    case "Emulator": return "gamecontroller"
    default: return "questionmark"
    }
  }

  private func openSettings() {
    triggerSelectionHaptic()
    presentSheet(.settings)
  }

  private func openAiPanel() {
    triggerSelectionHaptic()
    presentSheet(.aiPanel)
  }

  private func openBuildPanel() {
    triggerSelectionHaptic()
    presentSheet(.buildPanel)
  }

  private func openFilesPanel() {
    triggerSelectionHaptic()
    presentSheet(.filesystemPanel)
  }

  private func openRomPicker() {
    triggerSelectionHaptic()
    presentSheet(.romPicker)
  }

  private func openProjectPicker() {
    triggerSelectionHaptic()
    presentSheet(.projectPicker)
  }

  private func openProjectBrowser() {
    triggerSelectionHaptic()
    presentSheet(.projectBrowser)
  }

  private func openOracleTools() {
    triggerSelectionHaptic()
    presentSheet(.oracleTools)
  }

  private var projectShortcut: some View {
    Button {
      if canSave { openProjectBrowser() }
      else { classic = false }
    } label: {
      Label("Projects",systemImage:"folder").frame(minHeight:44)
    }
  }

  private func openPencilRemote() {
    if canvasFocused { leaveFocus() }
    presentSheet(.pencilRemote)
  }

  private func openRemoteDesktop() {
    triggerSelectionHaptic()
    presentSheet(.remoteDesktop)
  }

  private func focusDungeonRoom(_ roomID: Int) {
    guard roomID >= 0 else { return }
    triggerSelectionHaptic()
    selectedDungeonRoomID = roomID
    YazeIOSBridge.focusDungeonRoom(roomID)
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) {
      refreshDungeonRoomsIfNeeded(force: true)
    }
  }

  private func refreshDungeonRoomsIfNeeded(force: Bool = false) {
    if canvasFocused && !force { return }
    guard isDungeonEditor else {
      if force || !dungeonRooms.isEmpty {
        dungeonRooms = []
        selectedDungeonRoomID = nil
      }
      return
    }

    let rawRooms = YazeIOSBridge.getActiveDungeonRooms()
    var parsedRooms: [OverlayDungeonRoom] = []
    parsedRooms.reserveCapacity(rawRooms.count)

    var currentRoomID: Int?

    for dict in rawRooms {
      let numericID = (dict["room_id"] as? NSNumber)?.intValue ?? (dict["room_id"] as? Int)
      guard let roomID = numericID else { continue }
      let name = (dict["name"] as? String) ?? String(format: "Room 0x%03X", roomID)
      let isCurrent = (dict["is_current"] as? Bool) ??
        ((dict["is_current"] as? NSNumber)?.boolValue ?? false)
      if isCurrent {
        currentRoomID = roomID
      }
      parsedRooms.append(
        OverlayDungeonRoom(roomID: roomID, name: name, isCurrent: isCurrent)
      )
    }

    parsedRooms.sort { lhs, rhs in
      lhs.roomID < rhs.roomID
    }
    dungeonRooms = parsedRooms

    if let currentRoomID {
      selectedDungeonRoomID = currentRoomID
    } else if let selected = selectedDungeonRoomID,
              !parsedRooms.contains(where: { $0.roomID == selected }) {
      selectedDungeonRoomID = parsedRooms.first?.roomID
    }
  }

  private func triggerSelectionHaptic() {
    UISelectionFeedbackGenerator().selectionChanged()
  }

  private func dismissAllSheets() {
    showSettings = false
    showAiPanel = false
    showBuildPanel = false
    showFilesystemPanel = false
    showRomPicker = false
    showProjectPicker = false
    showExportPicker = false
    showMainMenu = false
    showProjectBrowser = false
    showOracleTools = false
    showRemoteDesktop = false
    showPencilRemote = false
  }

  private func presentSheet(_ target: OverlaySheetTarget) {
    dismissAllSheets()
    DispatchQueue.main.async {
      switch target {
      case .settings:
        showSettings = true
      case .aiPanel:
        showAiPanel = true
      case .buildPanel:
        showBuildPanel = true
      case .filesystemPanel:
        showFilesystemPanel = true
      case .romPicker:
        showRomPicker = true
      case .projectPicker:
        showProjectPicker = true
      case .exportPicker:
        showExportPicker = true
      case .mainMenu:
        showMainMenu = true
      case .projectBrowser:
        showProjectBrowser = true
      case .oracleTools:
        showOracleTools = true
      case .pencilRemote:
        showPencilRemote = true
      case .remoteDesktop:
        showRemoteDesktop = true
      case .proposals:
        showProposals = true
      case .reviews:
        showReviews = true
      case .worldAtlas:
        showWorldAtlas = true
      case .romInspector:
        showRomInspector = true
      }
    }
  }

  private func publishOverlayTopInsetIfNeeded(force: Bool = false) {
    let inset = overlayHeight
    if force || abs(inset - lastPublishedOverlayInset) >= 0.5 {
      lastPublishedOverlayInset = inset
      YazeIOSBridge.setOverlayTopInset(Double(inset))
    }
  }

  private func handleOverlayCommand(_ command: OverlayCommand) {
    if canvasFocused { leaveFocus() }
    switch command {
    case .showMenu:
      presentSheet(.mainMenu)
    case .openRom:
      presentSheet(.romPicker)
    case .openProject:
      presentSheet(.projectPicker)
    case .openAi:
      presentSheet(.aiPanel)
    case .openBuild:
      presentSheet(.buildPanel)
    case .openFiles:
      presentSheet(.filesystemPanel)
    case .openSettings:
      presentSheet(.settings)
    case .showPanelBrowser:
      triggerSelectionHaptic()
      YazeIOSBridge.showPanelBrowser()
    case .showCommandPalette:
      triggerSelectionHaptic()
      YazeIOSBridge.showCommandPalette()
    case .showProjectManager:
      triggerSelectionHaptic()
      YazeIOSBridge.showProjectManagement()
    case .showProjectFile:
      triggerSelectionHaptic()
      YazeIOSBridge.showProjectFileEditor()
    case .showProjectBrowser:
      presentSheet(.projectBrowser)
    case .showOracleTools:
      presentSheet(.oracleTools)
    case .showRemoteDesktop:
      if UIDevice.current.userInterfaceIdiom == .pad { openPencilRemote() }
      else { openRemoteDesktop() }
    case .hideOverlay:
      break  // Toolbar is always visible now
    case .showOverlay:
      break  // Toolbar is always visible now
    }
  }
}

private func tabletInkColor(_ word: Int) -> Color {
  Color(red: Double(word & 31) / 31, green: Double((word >> 5) & 31) / 31,
        blue: Double((word >> 10) & 31) / 31)
}

private struct TabletPaletteView: View {
  @State private var snapshot = YazeIOSBridge.tabletPalette()
  @State private var error: String?

  private var bank: String { snapshot["bank"] as? String ?? "" }
  private var index: Int { snapshot["index"] as? Int ?? 0 }
  private var capacity: Int { snapshot["count"] as? Int ?? 0 }
  private var columns: Int { max(1, snapshot["columns"] as? Int ?? 1) }
  private var selected: Int { snapshot["selected"] as? Int ?? 0 }
  private var colors: [Int] { snapshot["colors"] as? [Int] ?? [] }

  private func select(_ group: String, _ palette: Int, _ color: Int) {
    error = YazeIOSBridge.selectTabletBank(group, palette: palette, color: color)
      ? nil : "That palette is unavailable."
    snapshot = YazeIOSBridge.tabletPalette()
  }

  private func channel(_ name: String, shift: Int) -> some View {
    let component = Binding<Int>(
      get: { colors.indices.contains(selected) ? (colors[selected] >> shift) & 31 : 0 },
      set: { value in
        guard colors.indices.contains(selected) else { return }
        let word = (colors[selected] & ~(31 << shift)) | (value << shift)
        error = YazeIOSBridge.changeTabletColor(word, snapshot: snapshot)
        snapshot = YazeIOSBridge.tabletPalette()
      })
    return Stepper("\(name) \(component.wrappedValue)", value: component, in: 0...31)
      .monospacedDigit().frame(minHeight: 44)
  }

  private func swatch(_ i: Int) -> some View {
    Button { select(bank, index, i) } label: {
      VStack(spacing: 4) {
        RoundedRectangle(cornerRadius: 6).fill(tabletInkColor(colors[i]))
          .frame(height: 44)
          .overlay(RoundedRectangle(cornerRadius: 6).stroke(.secondary))
        HStack(spacing: 2) {
          if selected == i { Image(systemName: "checkmark") }
          Text("\(i % columns)").monospacedDigit()
        }
      }
    }
    .accessibilityLabel("Row \(i / columns), color \(i % columns)")
    .accessibilityValue(String(format: "SNES %04X", colors[i]))
    .accessibilityAddTraits(selected == i ? .isSelected : [])
  }

  var body: some View {
    ScrollView {
      if colors.indices.contains(selected) {
        VStack(alignment: .leading, spacing: 12) {
          Picker("Bank", selection: Binding(get: { bank }, set: { select($0, 0, 0) })) {
            ForEach(snapshot["banks"] as? [String] ?? [], id: \.self) { key in
              Text(key.replacingOccurrences(of: "_", with: " ").capitalized).tag(key)
            }
          }
          .pickerStyle(.menu).frame(minHeight: 44)
          Stepper("Palette \(index)", value: Binding(
            get: { index }, set: { select(bank, $0, 0) }), in: 0...max(0, capacity - 1))
            .frame(minHeight: 44)
          Text("Row \(selected / columns) · Color \(selected % columns)")
            .font(.headline)
          RoundedRectangle(cornerRadius: 8).fill(tabletInkColor(colors[selected]))
            .frame(height: 60)
          Text(String(format: "SNES $%04X", colors[selected])).monospacedDigit()
          channel("Red", shift: 0)
          channel("Green", shift: 5)
          channel("Blue", shift: 10)
          if let error { Text(error).foregroundStyle(.primary) }
          ForEach(0..<((colors.count + columns - 1) / columns), id: \.self) { row in
            Text("Row \(row)").font(.headline)
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 54))]) {
              ForEach((row * columns)..<min(colors.count, (row + 1) * columns),
                      id: \.self) { i in swatch(i) }
            }
          }
        }.frame(maxWidth: 940).padding()
      } else {
        ContentUnavailableView("Palette unavailable", systemImage: "paintpalette")
      }
    }
    .frame(maxWidth: .infinity, maxHeight: .infinity)
    .background(Color(uiColor: .systemBackground))
    .onReceive(Timer.publish(every: 0.5, on: .main, in: .common).autoconnect()) { _ in
      let live = YazeIOSBridge.tabletPalette()
      if !(live as NSDictionary).isEqual(snapshot as NSDictionary) { snapshot = live }
    }
  }
}

// Derived display data only. Offline callers keep the document revision and
// source bindings in their own selection callback.
struct TabletBrowserItem: Identifiable {
  enum Key: Hashable {
    case room(Int), object(Int), sheet(Int), ink(Int)
    case catalog(String) // Opaque page identity, never a ROM destination.
  }
  let id: Key
  let name: String
  var detail = ""
  var uses = 0
  var color: Int?
  var selected = false

  var number: Int? {
    switch id {
    case .room(let n), .object(let n), .sheet(let n), .ink(let n): return n
    case .catalog: return nil
    }
  }

  var canChoose: Bool {
    if case .ink = id { return color.map { (0...0x7FFF).contains($0) } ?? false }
    return true
  }

  func matches(_ query: String) -> Bool {
    let term = query.trimmingCharacters(in: .whitespacesAndNewlines)
    if term.isEmpty { return true }
    let prefix = term.lowercased().hasPrefix("0x") ? 2 : term.hasPrefix("$") ? 1 : 0
    let digits = term.dropFirst(prefix)
    if let value = Int(digits, radix: 16), value >= 0 {
      if case .ink = id, digits.count == 4 { return value == color }
      if value == number { return true }
    }
    return prefix == 0 && (name.localizedCaseInsensitiveContains(term)
      || detail.localizedCaseInsensitiveContains(term))
  }

  static func results(_ items: [Self], query: String, usedOnly: Bool) -> [Self] {
    items.filter { (!usedOnly || $0.uses > 0) && $0.matches(query) }
  }
}

struct TabletAssetBrowser: View {
  let items: [TabletBrowserItem]
  let query: String
  let choose: (TabletBrowserItem.Key) -> Void
  @State private var usedOnly = false

  var body: some View {
    let supportsUsage = items.contains { $0.uses > 0 }
    let results = TabletBrowserItem.results(items, query: query, usedOnly: supportsUsage && usedOnly)
    if supportsUsage {
      Toggle("Used in this room", isOn: $usedOnly).padding(.horizontal).frame(minHeight: 44)
    }
    if items.isEmpty {
      ContentUnavailableView("No items loaded", systemImage: "tray")
    } else if results.isEmpty {
      ContentUnavailableView.search(text: query)
    } else {
      List(results) { item in
        Button { if item.canChoose { choose(item.id) } } label: {
          HStack {
            if let word = item.color, item.canChoose {
              RoundedRectangle(cornerRadius: 5).fill(tabletInkColor(word))
                .overlay(RoundedRectangle(cornerRadius: 5).stroke(.secondary))
                .frame(width: 44, height: 44)
            }
            if let id = item.number { Text(String(format: "$%03X", id)).monospacedDigit() }
            VStack(alignment: .leading) {
              Text(item.name).foregroundStyle(.primary)
              if !item.detail.isEmpty { Text(item.detail).font(.subheadline).foregroundStyle(.secondary) }
              if item.uses > 0 { Text("In room × \(item.uses)").font(.caption) }
            }
            Spacer()
            if item.selected { Image(systemName: "checkmark") }
          }.frame(minHeight: 44)
        }
        .disabled(!item.canChoose)
        .accessibilityAddTraits(item.selected ? .isSelected : [])
      }
    }
  }
}

private struct TabletInspector: View {
  let dungeon: Bool
  let graphics: Bool
  private let inks = YazeIOSBridge.tabletInk()
  let rooms: [OverlayDungeonRoom]
  let context: [String: NSNumber]
  @Environment(\.dismiss) private var dismiss
  @State private var query = ""
  @State private var showTools = true
  @State private var fingerEditing = YazeIOSBridge.fingerTapEditing()
  @State private var problem: String?

  @State private var objectCounts: [NSNumber: NSNumber] = [:]
  @State private var sheetLabels: [NSNumber: String] = [:]

  private var browserItems: [TabletBrowserItem] {
    (0..<count).compactMap { id -> TabletBrowserItem? in
      let key = NSNumber(value: id)
      if dungeon {
        return TabletBrowserItem(id: showTools ? .object(id) : .room(id), name: title(id),
          uses: showTools ? objectCounts[key]?.intValue ?? 0 : 0,
          selected: id == (showTools ? tool : target))
      }
      if showTools {
        let word = inks.indices.contains(id) ? inks[id].intValue : -1
        return TabletBrowserItem(id: .ink(id), name: word < 0 ? "Reserved" : "Ink",
          detail: word < 0 ? "" : String(format: "$%04X", word), color: word, selected: id == tool)
      }
      guard let label = sheetLabels[key] else { return nil }
      return TabletBrowserItem(id: .sheet(id), name: label.isEmpty ? "Sheet" : label,
        selected: id == target && context["isScratch"]?.boolValue == false)
    }
  }

  private func selectItem(_ key: TabletBrowserItem.Key) {
    switch key {
    case .room(let id) where dungeon && !showTools,
         .object(let id) where dungeon && showTools,
         .sheet(let id) where graphics && !showTools,
         .ink(let id) where graphics && showTools:
      choose(id)
    default: break
    }
  }

  private var target: Int { context["target"]?.intValue ?? -1 }
  private var tool: Int { context["tool"]?.intValue ?? -1 }
  private var count: Int {
    if !showTools { return context["count"]?.intValue ?? 0 }
    return dungeon ? 0xF8 : context["limit"]?.intValue ?? 0
  }
  private var heading: String {
    if graphics { return showTools ? "Inks" : "Sheets" }
    if showTools { return dungeon ? "Objects" : "Tiles" }
    return dungeon ? "Rooms" : "Maps"
  }

  private func title(_ id: Int) -> String {
    if graphics { return showTools ? "Ink" : "Sheet" }
    if !dungeon { return showTools ? "Tile" : "Map" }
    if showTools { return YazeIOSBridge.tabletObjectName(id) }
    return rooms.first { $0.roomID == id }?.name ?? "Room"
  }

  private var matches: [Int] {
    let term = query.trimmingCharacters(in: .whitespacesAndNewlines)
    if term.isEmpty { return Array(0..<count) }
    let hex = term.lowercased().replacingOccurrences(of: "0x", with: "")
    let number = Int(hex, radix: 16)
    return (0..<count).filter { $0 == number || title($0).localizedCaseInsensitiveContains(term) }
  }

  private func choose(_ id: Int) {
    // The window may have changed documents while a sheet was visible.
    let live = YazeIOSBridge.tabletContext()
    guard YazeIOSBridge.tabletCanvasActive(),
          YazeIOSBridge.currentEditorType() == (graphics ? "Graphics" : dungeon ? "Dungeon" : "Overworld"),
          live["session"] == context["session"],
          live["isScratch"] == context["isScratch"],
          live["scratch"] == context["scratch"],
          !graphics || !showTools || inks == YazeIOSBridge.tabletInk(),
          live["target"] == context["target"] else {
      problem = "The canvas changed. Close this inspector and reopen it."
      return
    }
    let accepted = showTools ? YazeIOSBridge.chooseTabletTool(id)
                             : YazeIOSBridge.chooseTabletTarget(id)
    if accepted { dismiss() }
    else {
      problem = "This selection is unavailable. Check pending changes or custom assets in the full workspace."
    }
  }

  var body: some View {
    NavigationStack {
      VStack(spacing: 8) {
        if graphics {
          Text(YazeIOSBridge.tabletSourceLabel()).font(.headline).padding(.horizontal)
        }
        Picker("Inspect", selection: $showTools) {
          Text(graphics ? "Sheets" : dungeon ? "Rooms" : "Maps").tag(false)
          Text(graphics ? "Inks" : dungeon ? "Objects" : "Tiles").tag(true)
        }
        .pickerStyle(.segmented)
        .padding(.horizontal)
        .onChange(of: showTools) { _, _ in query = "" }

        if let problem {
          Text(problem).font(.callout).foregroundStyle(.primary).padding(.horizontal)
        }
        if showTools && dungeon {
          Button("Stop placing and select") { choose(-1) }
            .frame(minHeight: 44)
        }
        let choices = dungeon || graphics ? [] : matches
        if dungeon || graphics {
          TabletAssetBrowser(items: browserItems, query: query, choose: selectItem)
            .id(showTools)
            .task(id: showTools) {
              if dungeon { objectCounts = YazeIOSBridge.tabletRoomObjectCounts() }
              if graphics && !showTools { sheetLabels = YazeIOSBridge.tabletLoadedSheetLabels() }
            }
        } else if choices.isEmpty {
          ContentUnavailableView.search(text: query)
        } else if showTools {
          ScrollView {
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 80))]) {
              ForEach(choices, id: \.self) { id in
                Button { choose(id) } label: {
                  VStack {
                    if let data = YazeIOSBridge.tabletTilePixels(id),
                       data.count == 1024, let provider = CGDataProvider(data: data as CFData),
                       let image = CGImage(width: 16, height: 16, bitsPerComponent: 8,
                                           bitsPerPixel: 32, bytesPerRow: 64,
                                           space: CGColorSpaceCreateDeviceRGB(),
                                           bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                                           provider: provider, decode: nil, shouldInterpolate: false,
                                           intent: .defaultIntent) {
                      Image(decorative: image, scale: 1).interpolation(.none).resizable()
                        .frame(width: 48, height: 48)
                    }
                    Text(String(format: "%03X", id)).font(.body.monospacedDigit())
                    if id == tool { Image(systemName: "checkmark") }
                  }
                  .frame(minWidth: 64, minHeight: 64)
                }
                .accessibilityLabel(String(format: "Tile %03X", id))
                .accessibilityAddTraits(id == tool ? .isSelected : [])
              }
            }
            .padding(.horizontal)
          }
        } else {
          List(choices, id: \.self) { id in
            Button { choose(id) } label: {
              HStack {
                Text(String(format: "%03X", id)).monospacedDigit()
                Text(title(id)).foregroundStyle(.primary)
                Spacer()
                if id == target { Image(systemName: "checkmark") }
              }.frame(minHeight: 44)
            }
            .accessibilityAddTraits(id == target ? .isSelected : [])
          }
        }
        Toggle("Edit with finger taps", isOn: $fingerEditing)
          .frame(minHeight: 44)
          .padding(.horizontal)
          .onChange(of: fingerEditing) { _, enabled in
            YazeIOSBridge.setFingerTapEditing(enabled)
          }
        Text("Drag to pan, pinch to zoom. Use Pencil for precise edits.")
          .font(.footnote).foregroundStyle(.secondary).padding(.horizontal)
      }
      .navigationTitle(heading)
      .navigationBarTitleDisplayMode(.inline)
      .searchable(text: $query, prompt: "Hex ID or name")
      .toolbar {
        ToolbarItem(placement: .cancellationAction) { Button("Close") { dismiss() } }
      }
    }
  }
}

private struct OverlayGlyphButton: View {
  let systemImage: String
  let iconSize: CGFloat
  let controlSize: CGFloat
  let action: () -> Void

  var body: some View {
    Button(action: action) {
      Image(systemName: systemImage)
        .font(.system(size: iconSize, weight: .semibold))
        .frame(width: controlSize, height: controlSize)
    }
    .buttonStyle(.plain)
  }
}

private struct OverlayTopInsetKey: PreferenceKey {
  static var defaultValue: CGFloat = 0
  static func reduce(value: inout CGFloat, nextValue: () -> CGFloat) {
    value = max(value, nextValue())
  }
}

private struct OverlayMainMenuView: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var settingsStore: YazeSettingsStore
  @ObservedObject var buildStore: RemoteBuildStore

  let openRomPicker: () -> Void
  let openProjectPicker: () -> Void
  let openProjectBrowser: () -> Void
  let openOracleTools: () -> Void
  let openPencilRemote: () -> Void
  let openAiPanel: () -> Void
  let openBuildPanel: () -> Void
  let openFilesPanel: () -> Void
  let openSettings: () -> Void
  let openPanelBrowser: () -> Void
  let openCommandPalette: () -> Void
  let openProjectManager: () -> Void
  let openProjectFile: () -> Void

  var body: some View {
    let romLabel = settingsStore.settings.general.lastRomPath.isEmpty
      ? "No ROM loaded"
      : URL(fileURLWithPath: settingsStore.settings.general.lastRomPath).lastPathComponent
    let projectLabel = settingsStore.settings.general.lastProjectPath.isEmpty
      ? "No project"
      : URL(fileURLWithPath: settingsStore.settings.general.lastProjectPath).lastPathComponent
    let statusValue = settingsStore.statusMessage.isEmpty
      ? "Ready"
      : settingsStore.statusMessage
    let hasProject = !settingsStore.settings.general.lastProjectPath.isEmpty

    NavigationStack {
      List {
        Section {
          VStack(alignment: .leading, spacing: 4) {
            Text("Yaze")
              .font(.headline)
            Text("Quick access to project, tools, and settings")
              .font(.caption)
              .foregroundStyle(.secondary)
          }
          .padding(.vertical, 2)
        }

        Section("Quick Actions") {
          if UIDevice.current.userInterfaceIdiom == .pad {
            OverlayMenuRow(title: "Mac Remote", systemImage: "applepencil") {
              runAndDismiss(openPencilRemote)
            }
          }
          OverlayMenuRow(title: "Open ROM", systemImage: "folder") {
            runAndDismiss(openRomPicker)
          }
          OverlayMenuRow(title: "Open Project", systemImage: "folder.badge.person.crop") {
            runAndDismiss(openProjectPicker)
          }
          OverlayMenuRow(title: "Projects", systemImage: "folder.badge.gearshape") {
            runAndDismiss(openProjectBrowser)
          }
          OverlayMenuRow(title: "Oracle Tools", systemImage: "wand.and.stars") {
            runAndDismiss(openOracleTools)
          }
        }

        Section("Tools") {
          OverlayMenuRow(title: "Panel Browser", systemImage: "rectangle.stack") {
            runAndDismiss(openPanelBrowser)
          }
          OverlayMenuRow(title: "Command Palette", systemImage: "command") {
            runAndDismiss(openCommandPalette)
          }
          OverlayMenuRow(title: "AI Hosts", systemImage: "sparkles") {
            runAndDismiss(openAiPanel)
          }
          OverlayMenuRow(title: "Remote Build", systemImage: "hammer") {
            runAndDismiss(openBuildPanel)
          }
          OverlayMenuRow(title: "Files", systemImage: "doc.on.doc") {
            runAndDismiss(openFilesPanel)
          }
          OverlayMenuRow(title: "Settings", systemImage: "gearshape") {
            runAndDismiss(openSettings)
          }
        }

        Section("Project") {
          OverlayMenuRow(title: "Project Manager", systemImage: "tray.full",
                         isEnabled: hasProject) {
            runAndDismiss(openProjectManager)
          }
          OverlayMenuRow(title: "Project File", systemImage: "doc.text",
                         isEnabled: hasProject) {
            runAndDismiss(openProjectFile)
          }
        }

        Section("Status") {
          LabeledContent("ROM", value: romLabel)
          LabeledContent("Project", value: projectLabel)
          LabeledContent("State", value: statusValue)
            .foregroundStyle(statusValue == "Ready" ? .secondary : .primary)
        }
      }
      .listStyle(.insetGrouped)
      .navigationTitle("Menu")
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { dismiss() }
        }
      }
    }
  }

  private func runAndDismiss(_ action: () -> Void) {
    action()
    dismiss()
  }
}

private struct OverlayMenuRow: View {
  let title: String
  let systemImage: String
  var isEnabled: Bool = true
  let action: () -> Void

  var body: some View {
    Button(action: action) {
      HStack(spacing: 12) {
        Image(systemName: systemImage)
          .font(.system(size: 17, weight: .semibold))
          .frame(width: 28, height: 28)
          .foregroundColor(isEnabled ? .accentColor : .secondary)

        Text(title)
          .font(.body.weight(.medium))

        Spacer()

        Image(systemName: "chevron.right")
          .font(.caption2.weight(.semibold))
          .foregroundStyle(.tertiary)
      }
      .contentShape(Rectangle())
      .padding(.vertical, 4)
    }
    .buttonStyle(.plain)
    .disabled(!isEnabled)
    .opacity(isEnabled ? 1.0 : 0.45)
  }
}

struct SettingsView: View {
  @ObservedObject var settingsStore: YazeSettingsStore

  var body: some View {
    NavigationStack {
      Form {
        Section("General") {
          Toggle("Autosave", isOn: $settingsStore.settings.general.autosaveEnabled)
          Stepper("Autosave interval: \(Int(settingsStore.settings.general.autosaveInterval))s",
                  value: $settingsStore.settings.general.autosaveInterval,
                  in: 60...900,
                  step: 30)
        }
        Section("Performance") {
          Toggle("VSync", isOn: $settingsStore.settings.performance.vsync)
          Stepper("Target FPS: \(settingsStore.settings.performance.targetFps)",
                  value: $settingsStore.settings.performance.targetFps,
                  in: 30...120,
                  step: 10)
        }
        Section("Mobile UI") {
          Toggle("Large touch targets", isOn: $settingsStore.settings.mobile.largeTouchTargets)
          Slider(value: $settingsStore.settings.mobile.touchScale, in: 0.85...1.4, step: 0.05) {
            Text("Touch scale")
          }
          Text("Touch scale: \(settingsStore.settings.mobile.touchScale, specifier: "%.2f")")
            .font(.caption)
            .foregroundStyle(.secondary)
        }
        Section("AI Defaults") {
          TextField("Model", text: $settingsStore.settings.ai.model)
          Slider(value: $settingsStore.settings.ai.temperature, in: 0...1, step: 0.05) {
            Text("Temperature")
          }
          Text("Temp: \(settingsStore.settings.ai.temperature, specifier: "%.2f")")
            .font(.caption)
        }
      }
      .navigationTitle("Settings")
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Save") { settingsStore.saveAndReport() }
        }
      }
    }
  }
}

struct AiHostsView: View {
  @ObservedObject var settingsStore: YazeSettingsStore
  @State private var selectedHost: YazeSettings.AiHost?
  @State private var showAdd = false

  var body: some View {
    NavigationStack {
      List {
        Section("Active Host") {
          Picker("Host", selection: $settingsStore.settings.ai.activeHostId) {
            ForEach(settingsStore.settings.ai.hosts) { host in
              Text(host.label).tag(host.id)
            }
          }
        }

        Section("Hosts") {
          ForEach(settingsStore.settings.ai.hosts) { host in
            Button {
              selectedHost = host
            } label: {
              VStack(alignment: .leading) {
                Text(host.label)
                Text(host.baseUrl).font(.caption).foregroundStyle(.secondary)
              }
            }
          }
          .onDelete { indexSet in
            settingsStore.settings.ai.hosts.remove(atOffsets: indexSet)
            settingsStore.saveAndReport()
          }
        }

        Section("Profiles") {
          ForEach(settingsStore.settings.ai.profiles, id: \.name) { profile in
            Text("\(profile.name) · \(profile.model)")
          }
        }
      }
      .navigationTitle("AI Hosts")
      .toolbar {
        ToolbarItem(placement: .navigationBarTrailing) {
          Button("Add") { showAdd = true }
        }
        ToolbarItem(placement: .confirmationAction) {
          Button("Save") { settingsStore.saveAndReport() }
        }
      }
      .sheet(item: $selectedHost) { host in
        AiHostEditorView(settingsStore: settingsStore, host: host)
      }
      .sheet(isPresented: $showAdd) {
        AiHostEditorView(settingsStore: settingsStore,
                         host: YazeSettings.AiHost(id: UUID().uuidString,
                                                   label: "New Host",
                                                   baseUrl: "http://",
                                                   apiType: "openai",
                                                   supportsVision: false,
                                                   supportsTools: true,
                                                   supportsStreaming: true,
                                                   allowInsecure: false,
                                                   credentialId: ""))
      }
    }
  }
}

struct AiHostEditorView: View {
  @Environment(\.dismiss) var dismiss
  @ObservedObject var settingsStore: YazeSettingsStore
  @State var host: YazeSettings.AiHost
  @State private var apiKey: String = ""
  @State private var pingStatus: String = ""

  var body: some View {
    NavigationStack {
      Form {
        TextField("Label", text: $host.label)
        TextField("Base URL", text: $host.baseUrl)
        TextField("API Type", text: $host.apiType)
        Toggle("Supports Vision", isOn: $host.supportsVision)
        Toggle("Supports Tools", isOn: $host.supportsTools)
        Toggle("Supports Streaming", isOn: $host.supportsStreaming)
        Toggle("Allow Insecure", isOn: $host.allowInsecure)
        SecureField("API Key (stored in Keychain)", text: $apiKey)
        Button("Ping Host") { pingHost() }
        if !pingStatus.isEmpty {
          Text(pingStatus).font(.caption).foregroundStyle(.secondary)
        }
      }
      .navigationTitle("Host")
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Save") {
            upsertHost()
            dismiss()
          }
        }
      }
      .onAppear {
        if !host.credentialId.isEmpty,
           let value = try? KeychainStore.load(key: host.credentialId) {
          apiKey = value
        }
      }
    }
  }

  private func upsertHost() {
    var updated = host
    if !apiKey.isEmpty {
      if updated.credentialId.isEmpty {
        updated.credentialId = "yaze-ai-\(UUID().uuidString)"
      }
      try? KeychainStore.save(value: apiKey, forKey: updated.credentialId)
    }

    if let index = settingsStore.settings.ai.hosts.firstIndex(where: { $0.id == updated.id }) {
      settingsStore.settings.ai.hosts[index] = updated
    } else {
      settingsStore.settings.ai.hosts.append(updated)
    }
    settingsStore.saveAndReport()
  }

  private func pingHost() {
    guard let url = URL(string: host.baseUrl + "/health") else {
      pingStatus = "Invalid host URL"
      return
    }
    pingStatus = "Pinging..."
    URLSession.shared.dataTask(with: url) { _, response, error in
      DispatchQueue.main.async {
        if let error = error {
          pingStatus = "Ping failed: \(error.localizedDescription)"
          return
        }
        if let http = response as? HTTPURLResponse {
          pingStatus = "Ping status: \(http.statusCode)"
        } else {
          pingStatus = "Ping complete"
        }
      }
    }.resume()
  }
}

struct BuildQueueView: View {
  @ObservedObject var settingsStore: YazeSettingsStore
  @ObservedObject var buildStore: RemoteBuildStore

  var body: some View {
    NavigationStack {
      VStack {
        Form {
          Section("Remote Host") {
            Picker("Build Host", selection: $settingsStore.settings.ai.remoteBuildHostId) {
              ForEach(settingsStore.settings.ai.hosts) { host in
                Text(host.label).tag(host.id)
              }
            }
          }

          Section("Actions") {
            Button("Queue Build") { queueBuild() }
            Button("Queue Tests") { queueTests() }
            Button("Refresh Jobs") { refreshJobs() }
          }

          Section("Jobs") {
            if buildStore.jobs.isEmpty {
              Text("No queued jobs")
            }
            ForEach(buildStore.jobs) { job in
              VStack(alignment: .leading) {
                Text("\(job.kind.rawValue.uppercased()) · \(job.status.rawValue)")
                Text(job.message).font(.caption).foregroundStyle(.secondary)
              }
            }
          }
        }
        Text(buildStore.lastStatus).font(.caption).foregroundStyle(.secondary)
        if !buildStore.lastError.isEmpty {
          Text(buildStore.lastError).font(.caption).foregroundStyle(.red)
        }
      }
      .navigationTitle("Remote Build/Test")
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Save") { settingsStore.saveAndReport() }
        }
      }
    }
  }

  private func activeHost() -> YazeSettings.AiHost? {
    settingsStore.settings.ai.hosts.first(where: { $0.id == settingsStore.settings.ai.remoteBuildHostId })
  }

  private func queueBuild() {
    guard let host = activeHost() else { return }
    buildStore.enqueueBuild(host: host, projectPath: settingsStore.settings.general.lastProjectPath)
  }

  private func queueTests() {
    guard let host = activeHost() else { return }
    buildStore.enqueueTests(host: host, projectPath: settingsStore.settings.general.lastProjectPath)
  }

  private func refreshJobs() {
    guard let host = activeHost() else { return }
    buildStore.refreshJobs(host: host)
  }
}

struct FilesystemSettingsView: View {
  @ObservedObject var settingsStore: YazeSettingsStore
  let openRomPicker: () -> Void
  let openProjectPicker: () -> Void
  let presentExportPicker: (URL) -> Void
  @State private var showBundleImporter = false
  @State private var showFolderImporter = false

  var body: some View {
    NavigationStack {
      Form {
        Section("Roots") {
          ForEach(settingsStore.settings.filesystem.projectRootPaths, id: \.self) { path in
            Text(path)
          }
          .onDelete { indexSet in
            settingsStore.settings.filesystem.projectRootPaths.remove(atOffsets: indexSet)
          }
          Button("Add Project Root") { showFolderImporter = true }
        }

        Section("Defaults") {
          Picker("Default Root", selection: $settingsStore.settings.filesystem.defaultProjectRoot) {
            ForEach(settingsStore.settings.filesystem.projectRootPaths, id: \.self) { path in
              Text(path).tag(path)
            }
          }
          Toggle("Use Files App", isOn: $settingsStore.settings.filesystem.useFilesApp)
          Toggle("Use iCloud Sync", isOn: $settingsStore.settings.filesystem.useIcloudSync)
        }

        Section("Quick Actions") {
          Button("Open ROM") { openRomPicker() }
          Button("Open Project") { openProjectPicker() }
          Button("Export Project Bundle") { exportBundle() }
          Button("Open Project Bundle (Files/iCloud)") { showBundleImporter = true }
        }
      }
      .navigationTitle("Files")
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Save") { settingsStore.saveAndReport() }
        }
      }
      .fileImporter(isPresented: $showFolderImporter,
                    allowedContentTypes: [.folder],
                    allowsMultipleSelection: false) { result in
        switch result {
        case .success(let urls):
          guard let url = urls.first else { return }
          settingsStore.settings.filesystem.projectRootPaths.append(url.path)
          settingsStore.saveAndReport()
        case .failure:
          break
        }
      }
      .sheet(isPresented: $showBundleImporter) {
        DocumentPicker(
          // Files app sometimes exposes package directories as folders in the picker.
          // Accept `.folder` as a fallback and validate by contents in the open service.
          contentTypes: [.yazeProject, .folder],
          asCopy: false
        ) { url in
          do {
            try YazeProjectOpenService.openBundle(at: url, settingsStore: settingsStore)
          } catch {
            settingsStore.statusMessage = "Open failed: \(error.localizedDescription)"
          }
        }
      }
    }
  }

  private func exportBundle() {
    if let bundleURL = YazeProjectBundleService.exportBundle(settingsStore: settingsStore) {
      presentExportPicker(bundleURL)
    } else {
      settingsStore.statusMessage = "Export failed"
    }
  }
}
