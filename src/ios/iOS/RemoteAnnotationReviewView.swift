import SwiftUI
import UIKit

/// Browse rooms, overworld maps, and graphics sheets with `yaze-canvas-annotations` v1
/// overlays, PencilKit/vector drawing, and threaded replies synced to annotations.json.
struct RemoteAnnotationReviewView: View {
  enum StatusFilter: String, CaseIterable, Identifiable {
    case all = "All"
    case open = "Open"
    case addressed = "Addressed"
    case closed = "Closed"

    var id: String { rawValue }

    var apiValue: CanvasAnnotationStatus? {
      switch self {
      case .all: return nil
      case .open: return .open
      case .addressed: return .addressed
      case .closed: return .closed
      }
    }
  }

  @ObservedObject var apiClient: DesktopAPIClient
  var requestedTarget: Binding<CanvasTarget?>? = nil
  var isEmbeddedInNavigationStack: Bool = false
  var isProbing: Bool = false
  var onReconnect: (() -> Void)? = nil
  var onScanQR: (() -> Void)? = nil
  var onOpenConnect: (() -> Void)? = nil

  @State private var annotations: [CanvasAnnotation] = []
  @State private var statusFilter: StatusFilter = .open
  @State private var selectedTarget: CanvasTarget?
  @State private var customTargets: [CanvasTarget] = []
  @State private var targetImage: UIImage?
  @State private var imageError: String = ""
  @State private var isLoading = false
  @State private var isLoadingImage = false
  @State private var errorMessage = ""

  @State private var draftShapes: [CanvasShape] = []
  @State private var showCreateSheet = false
  @State private var showTargetPicker = false
  @State private var inspectedAnnotation: CanvasAnnotation?

  private var targetGroups: [(CanvasTarget, [CanvasAnnotation])] {
    var grouped: [CanvasTarget: [CanvasAnnotation]] = [:]
    for target in customTargets {
      grouped[target] = grouped[target] ?? []
    }
    for ann in annotations {
      if let parsed = ann.parsedTarget {
        grouped[parsed, default: []].append(ann)
      }
    }
    return grouped.sorted { $0.key < $1.key }
  }

  private var currentAnnotations: [CanvasAnnotation] {
    guard let selectedTarget else { return [] }
    return annotations.filter { $0.parsedTarget == selectedTarget }
  }

  var body: some View {
    Group {
      if isEmbeddedInNavigationStack {
        sidebar
          .navigationDestination(for: CanvasTarget.self) { target in
            targetDetailView(for: target)
          }
      } else {
        NavigationSplitView {
          sidebar
        } detail: {
          detailView
        }
      }
    }
    .sheet(isPresented: $showCreateSheet) {
      if let target = selectedTarget {
        CanvasAnnotationCreateSheet(
          apiClient: apiClient,
          target: target,
          draftShapes: draftShapes
        ) { created in
          draftShapes.removeAll()
          annotations.insert(created, at: 0)
          inspectedAnnotation = created
        }
      }
    }
    .sheet(isPresented: $showTargetPicker) {
      TargetJumpSheet { target in
        if !customTargets.contains(target) {
          customTargets.append(target)
        }
        selectedTarget = target
      }
    }
    .sheet(item: $inspectedAnnotation) { annotation in
      CanvasAnnotationThreadSheet(
        apiClient: apiClient,
        annotation: annotation,
        onUpdate: { updated in
          if let idx = annotations.firstIndex(where: { $0.id == updated.id }) {
            annotations[idx] = updated
          }
          inspectedAnnotation = updated
        },
        onDelete: { deletedId in
          annotations.removeAll { $0.id == deletedId }
          inspectedAnnotation = nil
        }
      )
    }
    .task(id: "\(apiClient.isConnected)-\(statusFilter.rawValue)") {
      applyRequestedTargetIfNeeded()
      if apiClient.isConnected {
        await refresh()
      }
    }
    .onAppear {
      applyRequestedTargetIfNeeded()
    }
    .onChange(of: requestedTarget?.wrappedValue) { _, _ in
      applyRequestedTargetIfNeeded()
    }
  }

  private func applyRequestedTargetIfNeeded() {
    guard let target = requestedTarget?.wrappedValue else { return }
    if !customTargets.contains(target) {
      customTargets.append(target)
    }
    selectedTarget = target
    draftShapes.removeAll()
    if apiClient.isConnected {
      loadTargetImage(target)
    }
    requestedTarget?.wrappedValue = nil
  }

  // MARK: - Sidebar

  private var sidebar: some View {
    List(selection: $selectedTarget) {
      if !errorMessage.isEmpty {
        Section {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.red)
            Text(errorMessage)
              .font(.caption)
            Spacer()
            Button("Dismiss") {
              errorMessage = ""
            }
            .font(.caption)
          }
        }
      }

      Section {
        Picker("Status", selection: $statusFilter) {
          ForEach(StatusFilter.allCases) { filter in
            Text(filter.rawValue).tag(filter)
          }
        }
        .pickerStyle(.segmented)
      }

      if !apiClient.isConnected {
        Section {
          CompanionDisconnectedView(
            title: "Desktop Disconnected",
            systemImage: "pencil.and.outline",
            subtitle: "Reconnect automatically or scan your Mac pairing QR to load annotations.json.",
            isProbing: isProbing,
            onReconnect: onReconnect,
            onScanQR: onScanQR,
            onOpenConnect: onOpenConnect
          )
        }
      } else if targetGroups.isEmpty && !isLoading {
        Section {
          Text("No annotations match \(statusFilter.rawValue)")
            .font(.subheadline)
            .foregroundStyle(.secondary)
          Button("Open a Room / Map / Sheet") {
            showTargetPicker = true
          }
        }
      } else {
        Section("Targets") {
          ForEach(targetGroups, id: \.0) { target, groupAnnotations in
            NavigationLink(value: target) {
              HStack {
                Image(systemName: iconForKind(target.kind))
                  .foregroundStyle(.secondary)
                Text(target.displayTitle)
                  .font(.subheadline.monospacedDigit())
                Spacer()
                if let maxPriority = groupAnnotations.map(\.priority).max(by: { $0.sortRank < $1.sortRank }) {
                  priorityBadge(maxPriority)
                }
                Text("\(groupAnnotations.count)")
                  .font(.caption.monospacedDigit())
                  .padding(.horizontal, 6)
                  .padding(.vertical, 2)
                  .background(Color.secondary.opacity(0.15))
                  .clipShape(Capsule())
              }
            }
          }
        }
      }
    }
    .navigationTitle("Annotate")
    .toolbar {
      ToolbarItem(placement: .topBarLeading) {
        Button {
          showTargetPicker = true
        } label: {
          Image(systemName: "plus.viewfinder")
        }
        .disabled(!apiClient.isConnected)
        .accessibilityLabel("Jump to target")
      }
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await refresh() }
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
      await refresh()
    }
  }

  // MARK: - Detail

  private var detailView: some View {
    Group {
      if let target = selectedTarget {
        targetDetailView(for: target)
      } else {
        ContentUnavailableView(
          "Select a Target",
          systemImage: "square.grid.3x3",
          description: Text("Choose a room, map, or sheet from the list or tap + to inspect and annotate.")
        )
      }
    }
  }

  private func targetDetailView(for target: CanvasTarget) -> some View {
    VStack(spacing: 10) {
          if !errorMessage.isEmpty {
            HStack(spacing: 8) {
              Image(systemName: "exclamationmark.triangle.fill")
                .foregroundStyle(.red)
              Text(errorMessage)
                .font(.caption)
              Spacer()
              Button("Retry") { Task { await refresh() } }
                .font(.caption.weight(.semibold))
              Button("Dismiss") { errorMessage = "" }
                .font(.caption)
            }
            .padding(10)
            .background(Color.red.opacity(0.12))
            .clipShape(RoundedRectangle(cornerRadius: 10))
            .padding(.horizontal)
          }

          if let image = targetImage {
            let space = CanvasCoordinateSpace.forTarget(target, imagePixelSize: image.size)
            PixelImageAnnotatorView(
              image: image,
              coordinateSpace: space,
              existingAnnotations: currentAnnotations,
              draftShapes: $draftShapes,
              selectedAnnotationId: inspectedAnnotation?.id
            ) { tapped in
              inspectedAnnotation = tapped
            }
            .padding(.horizontal)
          } else if isLoadingImage {
            ProgressView("Rendering \(target.displayTitle)…")
              .frame(height: 220)
          } else {
            ContentUnavailableView {
              Label("Preview Unavailable", systemImage: "photo")
            } description: {
              Text(imageError.isEmpty ? "Target artwork could not be rendered." : imageError)
            } actions: {
              Button("Reload Preview") {
                loadTargetImage(target)
              }
              .buttonStyle(.bordered)
            }
            .frame(height: 210)
          }

          HStack {
            if !draftShapes.isEmpty {
              Button {
                showCreateSheet = true
              } label: {
                Label("Save Note (\(draftShapes.count) marks)", systemImage: "checkmark.circle.fill")
              }
              .buttonStyle(.borderedProminent)
            } else {
              Button {
                showCreateSheet = true
              } label: {
                Label("New Whole-Target Note", systemImage: "plus.bubble")
              }
              .buttonStyle(.bordered)
            }
            Spacer()
          }
          .padding(.horizontal)

          List {
            Section("\(currentAnnotations.count) Annotations on \(target.displayTitle)") {
              ForEach(currentAnnotations) { annotation in
                Button {
                  inspectedAnnotation = annotation
                } label: {
                  annotationRow(annotation)
                }
                .buttonStyle(.plain)
                .swipeActions(edge: .trailing, allowsFullSwipe: false) {
                  Button(role: .destructive) {
                    deleteAnnotation(annotation)
                  } label: {
                    Label("Delete", systemImage: "trash")
                  }
                }
              }
            }
          }
        }
        .navigationTitle(target.displayTitle)
        .navigationBarTitleDisplayMode(.inline)
        .onChange(of: target) { _, newTarget in
          draftShapes.removeAll()
          loadTargetImage(newTarget)
        }
        .onAppear {
          if selectedTarget != target {
            selectedTarget = target
            draftShapes.removeAll()
          }
          loadTargetImage(target)
        }
  }

  // MARK: - Row & Badges

  private func annotationRow(_ annotation: CanvasAnnotation) -> some View {
    VStack(alignment: .leading, spacing: 5) {
      HStack(spacing: 6) {
        priorityBadge(annotation.priority)
        statusBadge(annotation.status)
        if !annotation.shapes.isEmpty {
          Label("\(annotation.shapes.count)", systemImage: "scribble")
            .font(.caption2)
            .foregroundStyle(.secondary)
        }
        if !annotation.replies.isEmpty {
          Label("\(annotation.replies.count)", systemImage: "bubble.right")
            .font(.caption2)
            .foregroundStyle(.secondary)
        }
        Spacer()
        Text(annotation.createdAt)
          .font(.caption2)
          .foregroundStyle(.tertiary)
          .lineLimit(1)
      }

      Text(annotation.note.isEmpty ? "(No text note)" : annotation.note)
        .font(.subheadline)
        .lineLimit(3)

      if let link = annotation.link, !link.isEmpty {
        Text(link)
          .font(.caption2.monospaced())
          .foregroundStyle(.secondary)
          .lineLimit(1)
      }
    }
    .padding(.vertical, 4)
  }

  private func iconForKind(_ kind: CanvasTargetKind) -> String {
    switch kind {
    case .room: return "square.grid.3x3"
    case .map: return "map"
    case .sheet: return "square.on.square"
    }
  }

  private func priorityBadge(_ priority: CanvasAnnotationPriority) -> some View {
    let color: Color = {
      switch priority {
      case .blocker: return .red
      case .bug: return .orange
      case .note: return .blue
      }
    }()
    return Text(priority.displayName)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.15))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }

  private func statusBadge(_ status: CanvasAnnotationStatus) -> some View {
    let color: Color = {
      switch status {
      case .open: return .blue
      case .addressed: return .orange
      case .closed: return .green
      }
    }()
    return Text(status.displayName)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.14))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }

  // MARK: - Networking

  private func refresh() async {
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      let fetched = try await apiClient.fetchCanvasAnnotations(status: statusFilter.apiValue)
      await MainActor.run {
        annotations = fetched
        isLoading = false
        if selectedTarget == nil, let first = fetched.first?.parsedTarget {
          selectedTarget = first
        }
      }
    } catch {
      await MainActor.run {
        errorMessage = error.localizedDescription
        isLoading = false
      }
    }
  }

  private func loadTargetImage(_ target: CanvasTarget) {
    guard apiClient.isConnected else { return }
    Task {
      await MainActor.run {
        isLoadingImage = true
        imageError = ""
      }
      do {
        let data = try await apiClient.fetchTargetPreviewImage(for: target)
        let img = UIImage(data: data)
        await MainActor.run {
          targetImage = img
          isLoadingImage = false
          if img == nil {
            imageError = "Decoded empty PNG"
          }
        }
      } catch {
        await MainActor.run {
          targetImage = nil
          isLoadingImage = false
          imageError = error.localizedDescription
        }
      }
    }
  }

  private func deleteAnnotation(_ annotation: CanvasAnnotation) {
    Task {
      do {
        try await apiClient.deleteCanvasAnnotation(id: annotation.id)
        await MainActor.run {
          annotations.removeAll { $0.id == annotation.id }
        }
      } catch {
        await MainActor.run {
          errorMessage = error.localizedDescription
        }
      }
    }
  }
}

// MARK: - Sheets

private struct TargetJumpSheet: View {
  @Environment(\.dismiss) private var dismiss
  @State private var kind: CanvasTargetKind = .room
  @State private var hexOrDecimalId = "0x25"

  let onSelect: (CanvasTarget) -> Void

  private var parsedTarget: CanvasTarget? {
    CanvasTarget(parsing: "\(kind.rawValue):\(hexOrDecimalId)")
  }

  var body: some View {
    NavigationStack {
      Form {
        Picker("Kind", selection: $kind) {
          ForEach(CanvasTargetKind.allCases, id: \.self) { item in
            Text(item.displayName).tag(item)
          }
        }
        .pickerStyle(.segmented)

        TextField("ID (e.g. 0x25, 0x1E, 0x140)", text: $hexOrDecimalId)
          .font(.body.monospaced())
          .autocorrectionDisabled()
          .textInputAutocapitalization(.never)

        if let parsed = parsedTarget {
          Text("Target: \(parsed.formatted)")
            .font(.caption.monospaced())
            .foregroundStyle(.secondary)
        } else {
          Text("Enter valid ID in 0x00..0x\(String(kind.maxId, radix: 16, uppercase: true))")
            .font(.caption)
            .foregroundStyle(.orange)
        }
      }
      .navigationTitle("Open Target")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Cancel") { dismiss() }
        }
        ToolbarItem(placement: .confirmationAction) {
          Button("Open") {
            if let parsed = parsedTarget {
              onSelect(parsed)
              dismiss()
            }
          }
          .disabled(parsedTarget == nil)
        }
      }
    }
    .presentationDetents([.medium])
  }
}

private struct CanvasAnnotationCreateSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let target: CanvasTarget
  let draftShapes: [CanvasShape]
  let onCreated: (CanvasAnnotation) -> Void

  @State private var priority: CanvasAnnotationPriority = .note
  @State private var note = ""
  @State private var category = ""
  @State private var link = ""
  @State private var isSaving = false
  @State private var errorMessage = ""

  var body: some View {
    NavigationStack {
      Form {
        if !errorMessage.isEmpty {
          Section {
            Text(errorMessage)
              .font(.caption)
              .foregroundStyle(.red)
          }
        }

        Section("Target & Shapes") {
          HStack {
            Text(target.formatted)
              .font(.body.monospaced())
            Spacer()
            Text("\(draftShapes.count) shape(s)")
              .font(.caption)
              .foregroundStyle(.secondary)
          }
        }

        Section("Priority") {
          Picker("Priority", selection: $priority) {
            ForEach(CanvasAnnotationPriority.allCases, id: \.self) { level in
              Text(level.displayName).tag(level)
            }
          }
          .pickerStyle(.segmented)
        }

        Section("Note") {
          TextEditor(text: $note)
            .frame(minHeight: 100)
        }

        Section("Metadata (Optional)") {
          TextField("Category", text: $category)
          TextField("Link (e.g. proposal:id#group)", text: $link)
            .autocorrectionDisabled()
            .textInputAutocapitalization(.never)
        }
      }
      .navigationTitle("New Annotation")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Cancel") { dismiss() }
        }
        ToolbarItem(placement: .confirmationAction) {
          Button("Save") {
            save()
          }
          .disabled(isSaving || (note.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && draftShapes.isEmpty))
        }
      }
    }
  }

  private func save() {
    isSaving = true
    errorMessage = ""
    let request = CanvasAnnotationCreateRequest(
      target: target.formatted,
      priority: priority,
      note: note.trimmingCharacters(in: .whitespacesAndNewlines),
      shapes: draftShapes,
      link: link.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? nil : link.trimmingCharacters(in: .whitespacesAndNewlines),
      category: category.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? nil : category.trimmingCharacters(in: .whitespacesAndNewlines)
    )
    Task {
      do {
        let created = try await apiClient.createCanvasAnnotation(request)
        await MainActor.run {
          onCreated(created)
          dismiss()
        }
      } catch {
        await MainActor.run {
          isSaving = false
          errorMessage = error.localizedDescription
        }
      }
    }
  }
}

private struct CanvasAnnotationThreadSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let annotation: CanvasAnnotation
  let onUpdate: (CanvasAnnotation) -> Void
  let onDelete: (String) -> Void

  @State private var status: CanvasAnnotationStatus
  @State private var replyText = ""
  @State private var replyLink = ""
  @State private var isWorking = false
  @State private var errorMessage = ""

  init(
    apiClient: DesktopAPIClient,
    annotation: CanvasAnnotation,
    onUpdate: @escaping (CanvasAnnotation) -> Void,
    onDelete: @escaping (String) -> Void
  ) {
    self.apiClient = apiClient
    self.annotation = annotation
    self.onUpdate = onUpdate
    self.onDelete = onDelete
    _status = State(initialValue: annotation.status)
  }

  var body: some View {
    NavigationStack {
      Form {
        if !errorMessage.isEmpty {
          Section {
            Text(errorMessage)
              .font(.caption)
              .foregroundStyle(.red)
          }
        }

        Section("Annotation") {
          HStack {
            Text(annotation.target)
              .font(.caption.monospaced())
            Spacer()
            Text(annotation.priority.displayName)
              .font(.caption.weight(.semibold))
          }

          Text(annotation.note.isEmpty ? "(No note)" : annotation.note)
            .font(.body)

          Picker("Status", selection: $status) {
            ForEach(CanvasAnnotationStatus.allCases, id: \.self) { value in
              Text(value.displayName).tag(value)
            }
          }
          .pickerStyle(.segmented)
          .onChange(of: status) { _, newStatus in
            guard newStatus != annotation.status else { return }
            updateStatus(newStatus)
          }

          if let rom = annotation.romSha1, !rom.isEmpty {
            Text("ROM SHA-1: \(rom.prefix(12))")
              .font(.caption2.monospaced())
              .foregroundStyle(.secondary)
          }
          if let link = annotation.link, !link.isEmpty {
            Text("Link: \(link)")
              .font(.caption2.monospaced())
              .foregroundStyle(.secondary)
          }
          Text("\(annotation.shapes.count) vector shape(s)")
            .font(.caption2)
            .foregroundStyle(.secondary)
        }

        Section("Replies (\(annotation.replies.count))") {
          if annotation.replies.isEmpty {
            Text("No replies yet")
              .font(.caption)
              .foregroundStyle(.secondary)
          } else {
            ForEach(annotation.replies) { reply in
              VStack(alignment: .leading, spacing: 3) {
                HStack {
                  Text(reply.author.isEmpty ? "unknown" : reply.author)
                    .font(.caption.weight(.semibold))
                  Spacer()
                  Text(reply.createdAt)
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                }
                Text(reply.text)
                  .font(.subheadline)
                if let link = reply.link, !link.isEmpty {
                  Text(link)
                    .font(.caption2.monospaced())
                    .foregroundStyle(.secondary)
                }
              }
              .padding(.vertical, 2)
            }
          }
        }

        Section("Reply") {
          TextEditor(text: $replyText)
            .frame(minHeight: 72)
          TextField("Link (optional)", text: $replyLink)
            .autocorrectionDisabled()
            .textInputAutocapitalization(.never)
          Button("Post Reply") {
            postReply()
          }
          .disabled(isWorking || replyText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }

        Section {
          Button("Delete Annotation", role: .destructive) {
            deleteSelf()
          }
          .disabled(isWorking)
        }
      }
      .navigationTitle("Annotation Thread")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { dismiss() }
        }
      }
    }
  }

  private func updateStatus(_ newStatus: CanvasAnnotationStatus) {
    isWorking = true
    errorMessage = ""
    Task {
      do {
        let updated = try await apiClient.updateCanvasAnnotation(
          id: annotation.id,
          CanvasAnnotationUpdateRequest(status: newStatus)
        )
        await MainActor.run {
          isWorking = false
          onUpdate(updated)
        }
      } catch {
        await MainActor.run {
          isWorking = false
          status = annotation.status
          errorMessage = error.localizedDescription
        }
      }
    }
  }

  private func postReply() {
    let trimmed = replyText.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { return }
    isWorking = true
    errorMessage = ""
    let trimmedLink = replyLink.trimmingCharacters(in: .whitespacesAndNewlines)
    Task {
      do {
        let updated = try await apiClient.replyToCanvasAnnotation(
          id: annotation.id,
          CanvasAnnotationReplyRequest(
            author: "scawful",
            text: trimmed,
            status: status,
            link: trimmedLink.isEmpty ? nil : trimmedLink
          )
        )
        await MainActor.run {
          isWorking = false
          replyText = ""
          replyLink = ""
          onUpdate(updated)
        }
      } catch {
        await MainActor.run {
          isWorking = false
          errorMessage = error.localizedDescription
        }
      }
    }
  }

  private func deleteSelf() {
    isWorking = true
    errorMessage = ""
    Task {
      do {
        try await apiClient.deleteCanvasAnnotation(id: annotation.id)
        await MainActor.run {
          onDelete(annotation.id)
          dismiss()
        }
      } catch {
        await MainActor.run {
          isWorking = false
          errorMessage = error.localizedDescription
        }
      }
    }
  }
}
