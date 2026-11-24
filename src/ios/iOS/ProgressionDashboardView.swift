import SwiftUI

/// Live Oracle Planning Board view: Focus beats, ROM-vs-Plan discrepancy checks,
/// Open Calls (`needs-you`), Updates feed, Pins, and Agents/Locks status.
struct ProgressionDashboardView: View {
  private let externalClient: DesktopAPIClient?
  var routeKind: GatewayAutoConnector.RouteKind = .offline
  var isProbing: Bool = false
  var onReconnect: (() -> Void)? = nil
  var onScanQR: (() -> Void)? = nil
  var onOpenConnect: (() -> Void)? = nil
  var onOpenAnnotate: ((CanvasTarget) -> Void)? = nil
  var onOpenImGui: (() -> Void)? = nil
  @StateObject private var fallbackClient = DesktopAPIClient()

  init(
    apiClient: DesktopAPIClient? = nil,
    routeKind: GatewayAutoConnector.RouteKind = .offline,
    isProbing: Bool = false,
    onReconnect: (() -> Void)? = nil,
    onScanQR: (() -> Void)? = nil,
    onOpenConnect: (() -> Void)? = nil,
    onOpenAnnotate: ((CanvasTarget) -> Void)? = nil,
    onOpenImGui: (() -> Void)? = nil
  ) {
    self.externalClient = apiClient
    self.routeKind = routeKind
    self.isProbing = isProbing
    self.onReconnect = onReconnect
    self.onScanQR = onScanQR
    self.onOpenConnect = onOpenConnect
    self.onOpenAnnotate = onOpenAnnotate
    self.onOpenImGui = onOpenImGui
  }

  var body: some View {
    ProgressionDashboardContent(
      apiClient: externalClient ?? fallbackClient,
      routeKind: routeKind,
      isProbing: isProbing,
      onReconnect: onReconnect,
      onScanQR: onScanQR,
      onOpenConnect: onOpenConnect,
      onOpenAnnotate: onOpenAnnotate,
      onOpenImGui: onOpenImGui
    )
  }
}

private struct ProgressionDashboardContent: View {
  @ObservedObject var apiClient: DesktopAPIClient
  let routeKind: GatewayAutoConnector.RouteKind
  let isProbing: Bool
  let onReconnect: (() -> Void)?
  let onScanQR: (() -> Void)?
  let onOpenConnect: (() -> Void)?
  let onOpenAnnotate: ((CanvasTarget) -> Void)?
  let onOpenImGui: (() -> Void)?

  @State private var atlas: BoardAtlasResponse?
  @State private var updates: [BoardUpdate] = []
  @State private var agents: BoardAgentsResponse?
  @State private var pins: [BoardPin] = []
  @State private var progressionByEntry: [String: BoardProgressionDetail] = [:]

  @State private var selectedAct: Int = 0 // 0 = All
  @State private var selectedBeatId: String?
  @State private var selectedEntry: BoardEntry?
  @State private var replyingToCall: BoardUpdate?
  @State private var showNewUpdateSheet = false

  @State private var isLoading = false
  @State private var isCheckingBeat = false
  @State private var errorMessage = ""

  private var beats: [BoardBeat] {
    let all = atlas?.tracker.beats ?? []
    guard selectedAct > 0 else { return all }
    return all.filter { $0.act == selectedAct }
  }

  private var selectedBeat: BoardBeat? {
    if let selectedBeatId, let match = beats.first(where: { $0.id == selectedBeatId }) {
      return match
    }
    return beats.first
  }

  private var entriesForSelectedBeat: [BoardEntry] {
    guard let beat = selectedBeat, let entries = atlas?.tracker.entries else { return [] }
    return entries.filter { $0.beat == beat.id }
  }

  private var openCalls: [BoardUpdate] {
    updates.filter(\.isOpenCall).reversed()
  }

  private var recentUpdates: [BoardUpdate] {
    Array(updates.reversed().prefix(25))
  }

  var body: some View {
    Group {
      if !apiClient.isConnected {
        CompanionDisconnectedView(
          title: "Planning Board Offline",
          systemImage: "diamond.fill",
          subtitle: "Reconnect automatically or scan your Mac pairing QR to load live Focus beats, Open Calls, and Agents.",
          isProbing: isProbing,
          onReconnect: onReconnect,
          onScanQR: onScanQR,
          onOpenConnect: onOpenConnect
        )
      } else {
        boardList
      }
    }
    .navigationTitle("Oracle Board")
    .navigationBarTitleDisplayMode(.inline)
    .toolbar {
      ToolbarItem(placement: .topBarLeading) {
        ConnectionRoutePill(route: routeKind, onTap: onOpenConnect)
      }
      ToolbarItem(placement: .topBarTrailing) {
        if let onOpenImGui {
          Button {
            onOpenImGui()
          } label: {
            Image(systemName: "macwindow")
          }
          .accessibilityLabel("Open Full ImGui Editor")
        }
      }
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          showNewUpdateSheet = true
        } label: {
          Image(systemName: "square.and.pencil")
        }
        .disabled(!apiClient.isConnected)
        .accessibilityLabel("Post board update")
      }
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await refreshAll() }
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
    .sheet(item: $selectedEntry) { entry in
      ProgressionEntryDetailSheet(
        apiClient: apiClient,
        entry: entry,
        cachedDetail: progressionByEntry[entry.id]
      ) { detail in
        progressionByEntry[entry.id] = detail
      }
    }
    .sheet(item: $replyingToCall) { call in
      BoardUpdateComposerSheet(
        apiClient: apiClient,
        replyingTo: call,
        defaultIds: call.ids
      ) { created in
        updates.append(created)
      }
    }
    .sheet(isPresented: $showNewUpdateSheet) {
      BoardUpdateComposerSheet(
        apiClient: apiClient,
        replyingTo: nil,
        defaultIds: []
      ) { created in
        updates.append(created)
      }
    }
    .task(id: apiClient.isConnected) {
      if apiClient.isConnected {
        await refreshAll()
      }
    }
  }

  // MARK: - Board Content

  private var boardList: some View {
    List {
      if !errorMessage.isEmpty {
        Section {
          HStack(spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
              .foregroundStyle(.orange)
            Text(errorMessage)
              .font(.caption)
            Spacer()
            Button("Retry") { Task { await refreshAll() } }
              .font(.caption.weight(.semibold))
          }
        }
      }

      exploreSection
      agentsAndLocksSection
      openCallsSection
      focusBeatsSection
      pinsSummarySection
      updatesFeedSection
    }
    .refreshable {
      await refreshAll()
    }
  }

  private var exploreSection: some View {
    Section("Explore & ROM Surfaces") {
      if let onOpenImGui {
        Button {
          onOpenImGui()
        } label: {
          Label {
            VStack(alignment: .leading, spacing: 2) {
              Text("Open Full ImGui Editor")
                .font(.subheadline.weight(.semibold))
              Text("Switch directly to the live SDL2 + ImGui ROM editor canvas")
                .font(.caption)
                .foregroundStyle(.secondary)
            }
          } icon: {
            Image(systemName: "macwindow")
              .foregroundStyle(.green)
          }
        }
      }

      NavigationLink {
        RomInspectorView(
          apiClient: apiClient,
          onOpenAnnotate: onOpenAnnotate,
          onOpenConnect: onOpenConnect
        )
      } label: {
        Label {
          VStack(alignment: .leading, spacing: 2) {
            Text("Live ROM Inspector")
              .font(.subheadline.weight(.semibold))
            Text("Dungeon rooms, overworld maps & graphics sheets")
              .font(.caption)
              .foregroundStyle(.secondary)
          }
        } icon: {
          Image(systemName: "square.grid.3x3.fill")
            .foregroundStyle(.orange)
        }
      }

      NavigationLink {
        WorldAtlasBrowserView(apiClient: apiClient, onOpenAnnotate: onOpenAnnotate)
      } label: {
        Label {
          VStack(alignment: .leading, spacing: 2) {
            Text("World Atlas")
              .font(.subheadline.weight(.semibold))
            Text("Overworld areas, 320 dungeon rooms & pins")
              .font(.caption)
              .foregroundStyle(.secondary)
          }
        } icon: {
          Image(systemName: "map.fill")
            .foregroundStyle(.blue)
        }
      }

      NavigationLink {
        ShowcaseBrowserView(apiClient: apiClient)
      } label: {
        Label {
          VStack(alignment: .leading, spacing: 2) {
            Text("Showcase Gallery")
              .font(.subheadline.weight(.semibold))
            Text("Browse & zoom agent verification screenshots")
              .font(.caption)
              .foregroundStyle(.secondary)
          }
        } icon: {
          Image(systemName: "photo.stack.fill")
            .foregroundStyle(.purple)
        }
      }
    }
  }

  private var agentsAndLocksSection: some View {
    Section("Agents & Locks") {
      NavigationLink {
        AgentsStatusView(apiClient: apiClient)
      } label: {
        VStack(alignment: .leading, spacing: 6) {
          HStack(spacing: 8) {
            let activeCount = agents?.board.filter { !$0.closed }.count ?? 0
            Label("\(activeCount) Active Agent\(activeCount == 1 ? "" : "s")", systemImage: "person.2.fill")
              .font(.subheadline.weight(.semibold))
            Spacer()
            if let locks = agents?.locks {
              lockBadge(title: "Heavy", locked: locks.isHeavyLocked)
              lockBadge(title: "ROM", locked: locks.isRomLocked)
            }
          }
          if let goal = agents?.goal, !goal.isEmpty {
            Text(goal)
              .font(.caption)
              .foregroundStyle(.secondary)
              .lineLimit(2)
          }
        }
      }
    }
  }

  private var openCallsSection: some View {
    Section("Open Calls (\(openCalls.count))") {
      if openCalls.isEmpty {
        Text("No open needs-you or blocked calls right now.")
          .font(.caption)
          .foregroundStyle(.secondary)
      } else {
        ForEach(openCalls) { call in
          VStack(alignment: .leading, spacing: 6) {
            HStack {
              statusPill(call.status)
              Text(call.agent)
                .font(.caption.weight(.semibold))
              Spacer()
              Text(shortTimestamp(call.ts))
                .font(.caption2)
                .foregroundStyle(.secondary)
            }
            Text(call.text)
              .font(.subheadline)
            updateExtrasStrip(call)
            HStack {
              if !call.ids.isEmpty {
                Text(call.ids.joined(separator: ", "))
                  .font(.caption2.monospaced())
                  .foregroundStyle(.secondary)
              }
              Spacer()
              Button("Reply") {
                replyingToCall = call
              }
              .font(.caption.weight(.semibold))
              .buttonStyle(.bordered)
            }
          }
          .padding(.vertical, 3)
        }
      }
    }
  }

  private var focusBeatsSection: some View {
    Section {
      Picker("Act", selection: $selectedAct) {
        Text("All Acts").tag(0)
        Text("Act 1").tag(1)
        Text("Act 2").tag(2)
        Text("Act 3").tag(3)
      }
      .pickerStyle(.segmented)

      if beats.isEmpty {
        Text("No progression beats loaded.")
          .font(.caption)
          .foregroundStyle(.secondary)
      } else {
        ScrollView(.horizontal, showsIndicators: false) {
          HStack(spacing: 8) {
            ForEach(beats) { beat in
              let isSelected = selectedBeat?.id == beat.id
              Button {
                selectedBeatId = beat.id
              } label: {
                VStack(alignment: .leading, spacing: 2) {
                  Text(beat.id)
                    .font(.caption2.monospaced().weight(.bold))
                  Text(beat.label)
                    .font(.caption)
                    .lineLimit(1)
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 6)
                .background(isSelected ? Color.accentColor : Color.secondary.opacity(0.14))
                .foregroundStyle(isSelected ? Color.white : Color.primary)
                .clipShape(RoundedRectangle(cornerRadius: 8))
              }
              .buttonStyle(.plain)
            }
          }
          .padding(.vertical, 2)
        }

        if let beat = selectedBeat {
          VStack(alignment: .leading, spacing: 4) {
            HStack {
              Text(beat.label)
                .font(.headline)
              Spacer()
              Button {
                Task { await checkDiscrepancies(for: entriesForSelectedBeat) }
              } label: {
                if isCheckingBeat {
                  ProgressView()
                } else {
                  Label("Check ROM", systemImage: "checkmark.shield")
                    .font(.caption)
                }
              }
              .buttonStyle(.bordered)
              .disabled(isCheckingBeat || entriesForSelectedBeat.isEmpty)
            }
            if !beat.subtitle.isEmpty {
              Text(beat.subtitle)
                .font(.caption)
                .foregroundStyle(.secondary)
            }
          }

          ForEach(entriesForSelectedBeat) { entry in
            Button {
              selectedEntry = entry
            } label: {
              entryRow(entry)
            }
            .buttonStyle(.plain)
          }
        }
      }
    } header: {
      Text("Focus Beats (\(atlas?.tracker.entries.count ?? 0) Items)")
    }
  }

  private var pinsSummarySection: some View {
    Section("Atlas Pins (\(pins.count))") {
      if pins.isEmpty {
        Text("No planning pins recorded.")
          .font(.caption)
          .foregroundStyle(.secondary)
      } else {
        ForEach(pins.prefix(5)) { pin in
          VStack(alignment: .leading, spacing: 3) {
            HStack {
              Text(pin.world.uppercased())
                .font(.caption2.weight(.bold))
                .padding(.horizontal, 6)
                .padding(.vertical, 1)
                .background(Color.blue.opacity(0.14))
                .clipShape(Capsule())
              Text("(\(pin.x), \(pin.y))")
                .font(.caption2.monospacedDigit())
                .foregroundStyle(.secondary)
              Spacer()
              Text(pin.author)
                .font(.caption2)
                .foregroundStyle(.secondary)
            }
            Text(pin.text)
              .font(.caption)
              .lineLimit(2)
          }
        }
      }
    }
  }

  private var updatesFeedSection: some View {
    Section("Updates Feed (\(updates.count))") {
      if recentUpdates.isEmpty {
        Text("No updates posted yet.")
          .font(.caption)
          .foregroundStyle(.secondary)
      } else {
        ForEach(recentUpdates) { item in
          VStack(alignment: .leading, spacing: 4) {
            HStack {
              statusPill(item.status)
              Text(item.agent)
                .font(.caption.weight(.semibold))
              Spacer()
              Text(shortTimestamp(item.ts))
                .font(.caption2)
                .foregroundStyle(.secondary)
            }
            Text(item.text)
              .font(.caption)
            updateExtrasStrip(item)
            if !item.ids.isEmpty || !item.ref.isEmpty {
              HStack(spacing: 8) {
                if !item.ids.isEmpty {
                  Text(item.ids.joined(separator: ", "))
                    .font(.caption2.monospaced())
                    .foregroundStyle(.blue)
                }
                if !item.ref.isEmpty {
                  Text(item.ref)
                    .font(.caption2.monospaced())
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                }
              }
            }
          }
          .padding(.vertical, 2)
        }
      }
    }
  }

  // MARK: - Subviews

  private func entryRow(_ entry: BoardEntry) -> some View {
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 6) {
        Text(entry.name)
          .font(.subheadline.weight(.semibold))
        Spacer()
        if let detail = progressionByEntry[entry.id] {
          if detail.hasDiscrepancy {
            Label("Mismatch", systemImage: "exclamationmark.triangle.fill")
              .font(.caption2.weight(.semibold))
              .padding(.horizontal, 6)
              .padding(.vertical, 2)
              .background(Color.orange.opacity(0.18))
              .foregroundStyle(.orange)
              .clipShape(Capsule())
          } else {
            Label("Synced", systemImage: "checkmark.circle.fill")
              .font(.caption2.weight(.semibold))
              .padding(.horizontal, 6)
              .padding(.vertical, 2)
              .background(Color.green.opacity(0.16))
              .foregroundStyle(.green)
              .clipShape(Capsule())
          }
        }
        if !entry.receipt.isEmpty && entry.receipt != "-" {
          Text(entry.receipt)
            .font(.caption2.monospaced())
            .foregroundStyle(.secondary)
        }
      }

      if !entry.location.isEmpty {
        Text(entry.location)
          .font(.caption)
          .foregroundStyle(.secondary)
      }
      if !entry.sram.isEmpty {
        Text("SRAM \(entry.sram)")
          .font(.caption2.monospaced())
          .foregroundStyle(.tertiary)
      }
    }
    .padding(.vertical, 2)
  }

  private func lockBadge(title: String, locked: Bool) -> some View {
    Text("\(title): \(locked ? "Held" : "Free")")
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background((locked ? Color.orange : Color.green).opacity(0.15))
      .foregroundStyle(locked ? .orange : .green)
      .clipShape(Capsule())
  }

  @ViewBuilder
  private func updateExtrasStrip(_ item: BoardUpdate) -> some View {
    if !item.media.isEmpty {
      let galleryItems = item.media.prefix(6).map { media in
        BoardGalleryItem(
          id: media.id,
          relativePath: media.displayFullPath,
          caption: media.caption
        )
      }
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 8) {
          ForEach(Array(item.media.prefix(6).enumerated()), id: \.element.id) { idx, media in
            BoardRemoteImageView(
              apiClient: apiClient,
              relativePath: media.displayThumbPath,
              caption: media.caption,
              pixelArt: true,
              enableLightbox: true,
              galleryItems: galleryItems,
              galleryIndex: idx
            )
            .frame(width: 78, height: 60)
          }
          if item.mediaTotal > item.media.count {
            Text("+\(item.mediaTotal - item.media.count)")
              .font(.caption2.weight(.semibold))
              .padding(.horizontal, 8)
              .padding(.vertical, 4)
              .background(Color.secondary.opacity(0.14))
              .clipShape(Capsule())
          }
        }
        .padding(.vertical, 2)
      }
    }

    if let rb = item.reviewBoard, !rb.id.isEmpty {
      NavigationLink {
        ReviewBoardDetailView(apiClient: apiClient, boardId: rb.id)
      } label: {
        HStack(spacing: 6) {
          Circle()
            .fill(rb.waiting ? Color.orange : Color.green)
            .frame(width: 7, height: 7)
          Image(systemName: "checklist.checked")
            .font(.caption2)
          Text(rb.title.isEmpty ? rb.id : rb.title)
            .font(.caption2.weight(.semibold))
            .lineLimit(1)
          if rb.questionCount > 0 {
            Text("· \(rb.questionCount) Q")
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 4)
        .background((rb.waiting ? Color.orange : Color.accentColor).opacity(0.12))
        .foregroundStyle(rb.waiting ? Color.orange : Color.accentColor)
        .clipShape(Capsule())
      }
      .buttonStyle(.plain)
    }
  }

  private func statusPill(_ status: String) -> some View {
    let color: Color = {
      switch status {
      case "done": return .green
      case "needs-you": return .orange
      case "blocked": return .red
      case "working": return .blue
      default: return .secondary
      }
    }()
    return Text(status)
      .font(.caption2.weight(.bold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.16))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }

  private func shortTimestamp(_ iso: String) -> String {
    guard iso.count >= 16 else { return iso }
    let start = iso.index(iso.startIndex, offsetBy: 5)
    let end = iso.index(iso.startIndex, offsetBy: 16)
    return String(iso[start..<end]).replacingOccurrences(of: "T", with: " ")
  }

  // MARK: - Networking

  private func refreshAll() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      async let atlasTask = apiClient.fetchBoardAtlas()
      async let updatesTask = apiClient.fetchBoardUpdates()
      async let agentsTask = apiClient.fetchBoardAgents()
      async let pinsTask = apiClient.fetchBoardPins()

      let (loadedAtlas, loadedUpdates, loadedAgents, loadedPins) = try await (
        atlasTask, updatesTask, agentsTask, pinsTask
      )
      await MainActor.run {
        atlas = loadedAtlas
        updates = loadedUpdates
        agents = loadedAgents
        pins = loadedPins
        if selectedBeatId == nil {
          selectedBeatId = loadedAtlas.tracker.beats.first?.id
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

  private func checkDiscrepancies(for entries: [BoardEntry]) async {
    await MainActor.run { isCheckingBeat = true }
    for entry in entries {
      if let detail = try? await apiClient.fetchBoardProgression(entryId: entry.id) {
        await MainActor.run {
          progressionByEntry[entry.id] = detail
        }
      }
    }
    await MainActor.run { isCheckingBeat = false }
  }
}

// MARK: - Progression Entry Detail Sheet

private struct ProgressionEntryDetailSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let entry: BoardEntry
  let cachedDetail: BoardProgressionDetail?
  let onLoaded: (BoardProgressionDetail) -> Void

  @State private var detail: BoardProgressionDetail?
  @State private var isLoading = false
  @State private var errorMessage = ""

  var body: some View {
    NavigationStack {
      List {
        Section("Board Entry") {
          LabeledContent("ID", value: entry.id)
          LabeledContent("Beat", value: entry.beat)
          LabeledContent("Location", value: entry.location)
          LabeledContent("Receipt", value: entry.receipt)
          if !entry.sram.isEmpty {
            LabeledContent("SRAM", value: entry.sram)
          }
          if !entry.note.isEmpty {
            Text(entry.note)
              .font(.caption)
              .foregroundStyle(.secondary)
          }
        }

        if let detail {
          Section("ROM vs Plan Check") {
            if detail.hasDiscrepancy {
              ForEach(detail.discrepancyReasons, id: \.self) { reason in
                Label(reason, systemImage: "exclamationmark.triangle.fill")
                  .font(.caption)
                  .foregroundStyle(.orange)
              }
            } else {
              Label("Matches indexed ROM & Yaze plan", systemImage: "checkmark.seal.fill")
                .font(.caption)
                .foregroundStyle(.green)
            }

            if !detail.evidence.isEmpty {
              Text(detail.evidence)
                .font(.caption)
            }
          }

          if !detail.rooms.isEmpty {
            Section("Indexed Chest Rooms (\(detail.rooms.count))") {
              ForEach(detail.rooms) { room in
                HStack {
                  Text("$\(room.id)")
                    .font(.caption.monospaced())
                  Text(room.label)
                    .font(.subheadline)
                  Spacer()
                  Text("×\(room.count)")
                    .font(.caption.monospacedDigit())
                    .foregroundStyle(.secondary)
                }
              }
            }
          }

          if let plan = detail.plan {
            Section("Linked Yaze Plan") {
              LabeledContent("Plan Item", value: plan.id)
              LabeledContent("Step", value: plan.step)
              if !plan.whereLocation.isEmpty {
                LabeledContent("Where", value: plan.whereLocation)
              }
              ForEach(plan.needs, id: \.step) { need in
                Text("Needed at \(need.step): \(need.what)")
                  .font(.caption)
              }
            }
          }
        } else if isLoading {
          Section {
            ProgressView("Fetching ROM & plan check…")
          }
        } else if !errorMessage.isEmpty {
          Section {
            Text(errorMessage)
              .font(.caption)
              .foregroundStyle(.red)
          }
        }
      }
      .navigationTitle(entry.name)
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .confirmationAction) {
          Button("Done") { dismiss() }
        }
      }
      .task {
        if let cachedDetail {
          detail = cachedDetail
        }
        await load()
      }
    }
  }

  private func load() async {
    isLoading = true
    errorMessage = ""
    do {
      let loaded = try await apiClient.fetchBoardProgression(entryId: entry.id)
      await MainActor.run {
        detail = loaded
        isLoading = false
        onLoaded(loaded)
      }
    } catch {
      await MainActor.run {
        isLoading = false
        errorMessage = error.localizedDescription
      }
    }
  }
}

// MARK: - Board Update / Reply Composer

private struct BoardUpdateComposerSheet: View {
  @Environment(\.dismiss) private var dismiss
  @ObservedObject var apiClient: DesktopAPIClient
  let replyingTo: BoardUpdate?
  let defaultIds: [String]
  let onPosted: (BoardUpdate) -> Void

  @State private var status = "note"
  @State private var text = ""
  @State private var idsText = ""
  @State private var isSubmitting = false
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

        if let replyingTo {
          Section("Replying To \(replyingTo.agent)") {
            Text(replyingTo.text)
              .font(.caption)
              .foregroundStyle(.secondary)
          }
        }

        Section("Status & Targets") {
          Picker("Status", selection: $status) {
            Text("Note").tag("note")
            Text("Done").tag("done")
            Text("Working").tag("working")
            Text("Needs You").tag("needs-you")
          }
          TextField("Entry IDs (comma separated)", text: $idsText)
            .font(.caption.monospaced())
            .autocorrectionDisabled()
            .textInputAutocapitalization(.never)
        }

        Section("Message (as scawful)") {
          TextEditor(text: $text)
            .frame(minHeight: 100)
        }
      }
      .navigationTitle(replyingTo == nil ? "Post Update" : "Reply to Call")
      .navigationBarTitleDisplayMode(.inline)
      .toolbar {
        ToolbarItem(placement: .cancellationAction) {
          Button("Cancel") { dismiss() }
        }
        ToolbarItem(placement: .confirmationAction) {
          Button("Post") {
            submit()
          }
          .disabled(isSubmitting || text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
        }
      }
      .onAppear {
        if idsText.isEmpty && !defaultIds.isEmpty {
          idsText = defaultIds.joined(separator: ",")
        }
      }
    }
    .presentationDetents([.medium])
  }

  private func submit() {
    let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { return }
    isSubmitting = true
    errorMessage = ""

    let ids = idsText
      .split(separator: ",")
      .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
      .filter { !$0.isEmpty }
    let ref = replyingTo.map { "reply:\($0.id)" } ?? ""

    Task {
      do {
        let created = try await apiClient.postBoardUpdate(
          BoardUpdatePostRequest(
            agent: "scawful",
            status: status,
            text: trimmed,
            ids: ids,
            ref: ref
          )
        )
        await MainActor.run {
          onPosted(created)
          dismiss()
        }
      } catch {
        await MainActor.run {
          isSubmitting = false
          errorMessage = error.localizedDescription
        }
      }
    }
  }
}
