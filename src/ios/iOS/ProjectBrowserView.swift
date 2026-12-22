import SwiftUI
import UniformTypeIdentifiers

/// iCloud-aware project document browser with sync status icons.
struct ProjectBrowserView: View {
  @Environment(\.dismiss) private var dismiss
  @State private var openError: String?
  @ObservedObject var documentManager: YazeDocumentManager
  @ObservedObject var settingsStore: YazeSettingsStore
  @ObservedObject var desktopClient: DesktopAPIClient
  @StateObject private var remote = YazePencilClient()
  @State private var macProject: YazePencilProject?
  @State private var showRemote = false
  @State private var macRefresh = 0
  @State private var showCreateSheet = false
  @State private var newProjectName = ""
  @State private var showLegacyMigration = false
  @State private var legacyBundles: [URL] = []

  var body: some View {
    List {
      if UIDevice.current.userInterfaceIdiom == .pad {
        Section("On your Mac") {
          Button { showRemote = true } label: {
            HStack(spacing: 12) {
              Image(systemName: "desktopcomputer").font(.title2)
              VStack(alignment: .leading, spacing: 4) {
                Text(macProject?.project ?? "Mac Remote").font(.headline)
                if let project = macProject {
                  Text(project.editor + (project.unsaved ? " · Unsaved changes" : " · No pending changes"))
                    .font(.subheadline).foregroundStyle(.secondary)
                } else {
                  Text("Connect to Yaze and work on the open project")
                    .font(.subheadline).foregroundStyle(.secondary)
                }
              }
              Spacer()
              if macProject?.live == true { Label("Live", systemImage:"applepencil").foregroundStyle(.teal) }
              Image(systemName: "chevron.right").foregroundStyle(.secondary)
            }.frame(minHeight:44)
          }
        }
        .task(id: macRefresh) {
          guard !showRemote else { return }
          macProject = nil
          let result = try? await remote.projectStatus()
          if !Task.isCancelled { macProject = result }
        }
      }
      Section {
        HStack {
          Image(systemName: documentManager.isICloudAvailable
                ? "checkmark.icloud" : "xmark.icloud")
            .foregroundStyle(documentManager.isICloudAvailable ? .green : .red)
          Text(documentManager.isICloudAvailable
               ? "iCloud Drive Connected"
               : "iCloud Not Available")
            .font(.subheadline)
        }
      }

      Section("Projects") {
        if let openError {
          Label(openError, systemImage: "exclamationmark.triangle")
            .font(.callout)
            .foregroundStyle(.secondary)
            .accessibilityIdentifier("project.openError")
        }
        if documentManager.documents.isEmpty {
          ContentUnavailableView("No Projects",
                                systemImage: "folder.badge.questionmark",
                                description: Text("Create a new project or import a ROM"))
        }

        ForEach(documentManager.documents) { doc in
          Button {
            openDocument(doc)
          } label: {
            HStack {
              VStack(alignment: .leading, spacing: 4) {
                Text(doc.name)
                  .font(.headline)
                if let date = doc.modifiedDate {
                  Text(date, style: .relative)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                }
              }
              Spacer()
              Image(systemName: doc.syncStatus.sfSymbolName)
                .foregroundStyle(syncColor(for: doc.syncStatus))
            }
          }
          .accessibilityIdentifier("project.open." + doc.name)
          .swipeActions(edge: .trailing) {
            if doc.syncStatus == .conflict {
              Button("Resolve") {
                // Open conflict resolver
              }
              .tint(.orange)
            }
          }
        }
      }

      if !legacyBundles.isEmpty {
        Section("Legacy Bundles Available") {
          ForEach(legacyBundles, id: \.self) { url in
            HStack {
              Image(systemName: "arrow.up.doc")
              Text(url.lastPathComponent)
              Spacer()
              Button("Migrate") {
                migrateLegacyBundle(url)
              }
              .buttonStyle(.bordered)
              .tint(.blue)
            }
          }
        }
      }
    }
    .navigationTitle("Projects")
    .fullScreenCover(isPresented: $showRemote, onDismiss: { macRefresh += 1 }) {
      YazePencilWorkspace(desktopClient: desktopClient, settingsStore: settingsStore)
    }
    .toolbar {
      ToolbarItem(placement: .primaryAction) {
        Button {
          showCreateSheet = true
        } label: {
          Image(systemName: "plus").accessibilityLabel("New project")
        }
      }
      ToolbarItem(placement: .topBarLeading) {
        Button {
          documentManager.startMonitoring()
          macRefresh += 1
        } label: {
          Image(systemName: "arrow.clockwise").accessibilityLabel("Refresh projects")
        }
      }
    }
    .fullScreenCover(isPresented: $showCreateSheet) {
      createProjectSheet
    }
    .onAppear {
      documentManager.startMonitoring()
      legacyBundles = documentManager.detectLegacyBundles()
    }
  }

  private var createProjectSheet: some View {
    NavigationStack {
      Form {
        TextField("Project Name", text: $newProjectName)
      }
      .navigationTitle("New Project")
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Cancel") { showCreateSheet = false }
        }
        ToolbarItem(placement: .confirmationAction) {
          Button("Create") {
            createProject()
            showCreateSheet = false
          }
          .disabled(newProjectName.isEmpty)
        }
      }
    }
  }

  private func openDocument(_ doc: DocumentInfo) {
    if doc.syncStatus == .downloading {
      documentManager.downloadDocument(at: doc.url)
      return
    }
    openError = nil
    do {
      try YazeProjectOpenService.openBundle(at: doc.url, settingsStore: settingsStore)
      dismiss()
    } catch {
      openError = error.localizedDescription
      settingsStore.statusMessage = "Open failed: \(error.localizedDescription)"
    }
  }

  private func createProject() {
    documentManager.createDocument(name: newProjectName) { _ in
      newProjectName = ""
    }
  }

  private func migrateLegacyBundle(_ url: URL) {
    let dest = (documentManager.iCloudContainerURL ?? documentManager.localDocumentsURL)
      .appendingPathComponent("\(url.deletingPathExtension().lastPathComponent).yazeproj")

    YazeProjectDocument.migrateFromLegacy(
      legacyBundleURL: url,
      destinationURL: dest
    ) { result in
      DispatchQueue.main.async {
        switch result {
        case .success:
          documentManager.startMonitoring()
          legacyBundles.removeAll { $0 == url }
        case .failure:
          settingsStore.statusMessage = "Migration failed"
        }
      }
    }
  }

  private func syncColor(for status: DocumentSyncStatus) -> Color {
    switch status {
    case .synced: return .green
    case .downloading, .uploading: return .blue
    case .conflict: return .orange
    case .error: return .red
    case .local: return .secondary
    }
  }
}
