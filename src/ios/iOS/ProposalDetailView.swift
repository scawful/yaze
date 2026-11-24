import SwiftUI
import UIKit

struct ProposalDetailView: View {
  enum PreviewMode: String, CaseIterable, Identifiable {
    case pager = "Pages"
    case compare = "Before / After"

    var id: String { rawValue }
  }

  @ObservedObject var apiClient: DesktopAPIClient
  let initialSummary: ProposalSummary
  var initialBoardEntry: BoardProposalEntry? = nil
  var onUpdated: ((ProposalSummary) -> Void)?

  @State private var detail: ProposalDetail?
  @State private var boardEntry: BoardProposalEntry?
  @State private var previewImages: [Int: UIImage] = [:]
  @State private var previewErrors: [Int: String] = [:]
  @State private var selectedPreviewIndex: Int = 0
  @State private var previewMode: PreviewMode = .pager
  @State private var beforePreviewIndex: Int = 0
  @State private var afterPreviewIndex: Int = 1

  @State private var isLoading = false
  @State private var isSubmitting = false
  @State private var isLaunchingPlaytest = false
  @State private var errorMessage = ""
  @State private var conflictDetected = false
  @State private var statusBanner = ""

  @State private var commentText = ""
  @State private var selectedTags: Set<String> = []
  @State private var selectedVariantId = ""
  @State private var storyLines: [String] = ["", "", ""]
  @State private var didSeedBoardFields = false
  @State private var showMarkupSheet = false
  @State private var draftShapes: [CanvasShape] = []
  @State private var markupPreviewIndex: Int = 0

  private var summary: ProposalSummary {
    detail?.asSummary ?? initialSummary
  }

  private var activeBoardEntry: BoardProposalEntry? {
    boardEntry ?? initialBoardEntry
  }

  private var resolvedReviewBoardId: String {
    let fromBoard = activeBoardEntry?.reviewBoardId ?? ""
    if !fromBoard.isEmpty { return fromBoard }
    return summary.reviewBoardId ?? ""
  }

  private var effectivePreviews: [ProposalPreviewRef] {
    if let loaded = detail?.previews, !loaded.isEmpty {
      return loaded
    }
    if let boardPreviews = activeBoardEntry?.previews, !boardPreviews.isEmpty {
      return boardPreviews.enumerated().map { idx, bp in
        ProposalPreviewRef(index: idx, label: bp.caption, url: bp.displayFullPath)
      }
    }
    return []
  }

  private var usingBoardPreviewFallback: Bool {
    (detail?.previews.isEmpty ?? true) && !(activeBoardEntry?.previews.isEmpty ?? true)
  }

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 16) {
        if !errorMessage.isEmpty {
          errorBanner
        }
        if !statusBanner.isEmpty {
          Label(statusBanner, systemImage: "checkmark.circle.fill")
            .font(.subheadline)
            .foregroundStyle(.green)
            .padding(10)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.green.opacity(0.12))
            .clipShape(RoundedRectangle(cornerRadius: 10))
        }

        headerCard
        previewSection
        if let entry = activeBoardEntry, !entry.variants.isEmpty {
          variantsSection(entry.variants)
        }
        if let beat = activeBoardEntry?.storyBeat {
          storyBeatSection(beat)
        }
        actionButtonsSection
        commentComposerSection
        feedbackHistorySection
      }
      .padding()
    }
    .navigationTitle(summary.displayTitle)
    .navigationBarTitleDisplayMode(.inline)
    .toolbar {
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await loadDetail() }
        } label: {
          if isLoading {
            ProgressView()
          } else {
            Image(systemName: "arrow.clockwise")
          }
        }
      }
    }
    .sheet(isPresented: $showMarkupSheet) {
      markupSheet
    }
    .task {
      await loadDetail()
    }
  }

  // MARK: - Sections

  private var errorBanner: some View {
    VStack(alignment: .leading, spacing: 8) {
      Label(errorMessage, systemImage: "exclamationmark.triangle.fill")
        .font(.subheadline)
        .foregroundStyle(.red)
      if conflictDetected {
        Button("Refresh Proposal Revision") {
          Task { await loadDetail() }
        }
        .buttonStyle(.borderedProminent)
        .font(.caption)
      }
    }
    .padding(12)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color.red.opacity(0.12))
    .clipShape(RoundedRectangle(cornerRadius: 10))
  }

  private var headerCard: some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(spacing: 8) {
        Label(summary.proposalKind.displayName, systemImage: summary.proposalKind.systemImage)
          .font(.caption.weight(.semibold))
          .padding(.horizontal, 8)
          .padding(.vertical, 4)
          .background(Color.blue.opacity(0.14))
          .clipShape(Capsule())

        statePill(summary.state)
        verdictPill(summary.verdict)

        Spacer()

        Text("rev \(summary.revision)")
          .font(.caption.monospacedDigit())
          .foregroundStyle(.secondary)
      }

      if !summary.summary.isEmpty {
        Text(summary.summary)
          .font(.subheadline)
      }

      HStack(spacing: 12) {
        if !summary.target.isEmpty {
          Label(summary.target, systemImage: "scope")
        }
        if !summary.author.isEmpty {
          Label(summary.author, systemImage: "person")
        }
        if !summary.branch.isEmpty {
          Label(summary.branch, systemImage: "arrow.triangle.branch")
        }
      }
      .font(.caption)
      .foregroundStyle(.secondary)
      .lineLimit(1)

      if !summary.revisionSha256.isEmpty {
        Text("SHA \(summary.revisionSha256.prefix(12))")
          .font(.caption2.monospaced())
          .foregroundStyle(.tertiary)
      }

      if let entry = activeBoardEntry {
        ProposalV2BadgesView(entry: entry, showBoardTag: false)
      }

      if !resolvedReviewBoardId.isEmpty || !(activeBoardEntry?.playtest?.rom.isEmpty ?? true) {
        HStack(spacing: 8) {
          if !resolvedReviewBoardId.isEmpty {
            NavigationLink {
              ReviewBoardDetailView(apiClient: apiClient, boardId: resolvedReviewBoardId)
            } label: {
              Label("Open Review Board", systemImage: "checklist.checked")
                .font(.caption.weight(.semibold))
            }
            .buttonStyle(.bordered)
          }

          if let romPath = activeBoardEntry?.playtest?.rom, !romPath.isEmpty {
            Button {
              Task { await launchPlaytest() }
            } label: {
              if isLaunchingPlaytest {
                ProgressView()
                  .controlSize(.small)
              } else {
                Label("Playtest on Mac", systemImage: "play.fill")
                  .font(.caption.weight(.semibold))
              }
            }
            .buttonStyle(.bordered)
            .tint(.purple)
            .disabled(isLaunchingPlaytest || !apiClient.isConnected)
          }
        }
        .padding(.top, 2)
      }
    }
    .padding(12)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color(.secondarySystemGroupedBackground))
    .clipShape(RoundedRectangle(cornerRadius: 12))
  }

  private var previewSection: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text("Previews (\(effectivePreviews.count))")
          .font(.headline)
        Spacer()
        if effectivePreviews.count >= 2 {
          Picker("View", selection: $previewMode) {
            ForEach(PreviewMode.allCases) { mode in
              Text(mode.rawValue).tag(mode)
            }
          }
          .pickerStyle(.segmented)
          .frame(maxWidth: 210)
        }
      }

      if effectivePreviews.isEmpty {
        RoundedRectangle(cornerRadius: 12)
          .fill(Color(.secondarySystemGroupedBackground))
          .frame(height: 150)
          .overlay {
            if isLoading {
              ProgressView("Loading previews…")
            } else {
              VStack(spacing: 6) {
                Image(systemName: "photo.on.rectangle.angled")
                  .font(.title2)
                  .foregroundStyle(.secondary)
                Text("No preview images attached")
                  .font(.caption)
                  .foregroundStyle(.secondary)
              }
            }
          }
      } else if previewMode == .compare && effectivePreviews.count >= 2 {
        VStack(spacing: 8) {
          HStack {
            Picker("Before", selection: $beforePreviewIndex) {
              ForEach(effectivePreviews) { ref in
                Text(ref.label.isEmpty ? "Page \(ref.index + 1)" : ref.label).tag(ref.index)
              }
            }
            .pickerStyle(.menu)
            Spacer()
            Picker("After", selection: $afterPreviewIndex) {
              ForEach(effectivePreviews) { ref in
                Text(ref.label.isEmpty ? "Page \(ref.index + 1)" : ref.label).tag(ref.index)
              }
            }
            .pickerStyle(.menu)
          }
          .font(.caption)

          BeforeAfterImageView(
            beforeImage: previewImages[beforePreviewIndex],
            afterImage: previewImages[afterPreviewIndex],
            beforeLabel: effectivePreviews.first(where: { $0.index == beforePreviewIndex })?.label ?? "Before",
            afterLabel: effectivePreviews.first(where: { $0.index == afterPreviewIndex })?.label ?? "After"
          )
        }
      } else {
        TabView(selection: $selectedPreviewIndex) {
          ForEach(effectivePreviews) { ref in
            VStack(spacing: 8) {
              ZStack {
                RoundedRectangle(cornerRadius: 12)
                  .fill(Color.black.opacity(0.92))

                if let image = previewImages[ref.index] {
                  NearestNeighborImageView(image: image)
                    .padding(6)
                } else if let err = previewErrors[ref.index] {
                  VStack(spacing: 6) {
                    Image(systemName: "exclamationmark.triangle")
                      .foregroundStyle(.orange)
                    Text(err)
                      .font(.caption)
                      .foregroundStyle(.secondary)
                  }
                } else {
                  ProgressView()
                    .tint(.white)
                }
              }
              .frame(height: 270)
              .clipShape(RoundedRectangle(cornerRadius: 12))

              HStack {
                Text(ref.label.isEmpty ? "Preview #\(ref.index + 1)" : ref.label)
                  .font(.caption.weight(.medium))
                Spacer()
                if ref.width > 0 && ref.height > 0 {
                  Text("\(ref.width)×\(ref.height)")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.secondary)
                }
                if previewImages[ref.index] != nil {
                  Button {
                    markupPreviewIndex = ref.index
                    showMarkupSheet = true
                  } label: {
                    Label("Mark Up", systemImage: "pencil.tip.crop.circle")
                      .font(.caption)
                  }
                  .buttonStyle(.bordered)
                }
              }
            }
            .tag(ref.index)
          }
        }
        .tabViewStyle(.page(indexDisplayMode: effectivePreviews.count > 1 ? .automatic : .never))
        .frame(height: 320)
      }
    }
  }

  private func variantsSection(_ variants: [BoardProposalVariant]) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      Text("Variant")
        .font(.headline)
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 8) {
          ForEach(variants) { variant in
            let isSelected = selectedVariantId == variant.id
            Button {
              selectedVariantId = isSelected ? "" : variant.id
            } label: {
              VStack(alignment: .leading, spacing: 2) {
                Text(variant.label)
                  .font(.caption.weight(.semibold))
                if !variant.caption.isEmpty {
                  Text(variant.caption)
                    .font(.caption2)
                    .foregroundStyle(isSelected ? Color.white.opacity(0.85) : Color.secondary)
                    .lineLimit(1)
                }
              }
              .padding(.horizontal, 10)
              .padding(.vertical, 6)
              .background(isSelected ? Color.accentColor : Color(.secondarySystemGroupedBackground))
              .foregroundStyle(isSelected ? Color.white : Color.primary)
              .clipShape(RoundedRectangle(cornerRadius: 8))
            }
            .buttonStyle(.plain)
          }
        }
      }
    }
  }

  private func storyBeatSection(_ beat: BoardProposalStoryBeat) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(spacing: 8) {
        Text("SNES Story Beat")
          .font(.headline)
        Spacer()
        if !beat.speaker.isEmpty {
          Text(beat.speaker)
            .font(.caption2.weight(.semibold))
            .foregroundStyle(.secondary)
        }
        if !beat.messageId.isEmpty {
          Text("Msg \(beat.messageId)")
            .font(.caption2.monospaced())
            .foregroundStyle(.secondary)
        }
        if !beat.room.isEmpty {
          Text(beat.room)
            .font(.caption2.monospaced())
            .foregroundStyle(.secondary)
        }
      }

      Text("123456789012345678901 · 21-char SNES guide")
        .font(.caption2.monospaced())
        .foregroundStyle(.secondary)

      ForEach(0..<3, id: \.self) { idx in
        HStack(spacing: 8) {
          TextField("Line \(idx + 1)", text: Binding(
            get: { storyLines.indices.contains(idx) ? storyLines[idx] : "" },
            set: { newValue in
              while storyLines.count <= idx { storyLines.append("") }
              storyLines[idx] = String(newValue.prefix(28))
            }
          ))
          .font(.callout.monospaced())
          .textFieldStyle(.roundedBorder)

          let count = storyLines.indices.contains(idx) ? storyLines[idx].count : 0
          Text("\(count)/21")
            .font(.caption2.monospacedDigit())
            .foregroundStyle(count > 21 ? .red : .secondary)
            .frame(width: 40, alignment: .trailing)
        }
      }

      Button {
        Task { await saveStoryBeat() }
      } label: {
        Label("Save Story Beat (Canon Approval)", systemImage: "text.bubble.fill")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.bordered)
      .tint(.blue)
      .disabled(isSubmitting || !apiClient.isConnected || apiClient.health?.boardProxy != true)
    }
    .padding(12)
    .background(Color(.secondarySystemGroupedBackground))
    .clipShape(RoundedRectangle(cornerRadius: 12))
  }

  private var actionButtonsSection: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text("Review Decision")
        .font(.headline)

      HStack(spacing: 10) {
        Button {
          Task { await submitDecision(.approve) }
        } label: {
          Label("Approve", systemImage: "checkmark.circle.fill")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)
        .tint(.green)
        .disabled(isSubmitting || !apiClient.isConnected)

        Button {
          Task { await submitDecision(.needsChanges) }
        } label: {
          Label("Changes", systemImage: "exclamationmark.bubble.fill")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)
        .tint(.orange)
        .disabled(isSubmitting || !apiClient.isConnected)
      }

      Button {
        Task { await updateState(.later) }
      } label: {
        Label("Keep for Later", systemImage: "clock.arrow.circlepath")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.bordered)
      .disabled(
          isSubmitting || !apiClient.isConnected || summary.state == .applied ||
              summary.state == .landed)
    }
  }

  private var commentComposerSection: some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack {
        Text("Comment & Markup")
          .font(.headline)
        Spacer()
        if !draftShapes.isEmpty {
          Label("\(draftShapes.count) shapes", systemImage: "scribble.variable")
            .font(.caption)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(Color.purple.opacity(0.15))
            .clipShape(Capsule())
          Button("Clear") {
            draftShapes.removeAll()
          }
          .font(.caption)
        }
      }

      ProposalQuickTagsStrip(selectedTags: $selectedTags)

      TextEditor(text: $commentText)
        .frame(minHeight: 84)
        .padding(6)
        .background(Color(.secondarySystemGroupedBackground))
        .clipShape(RoundedRectangle(cornerRadius: 10))
        .overlay(
          RoundedRectangle(cornerRadius: 10)
            .stroke(Color.secondary.opacity(0.25), lineWidth: 1)
        )

      Button {
        Task { await submitDecision(.comment) }
      } label: {
        Label("Send Comment", systemImage: "paperplane.fill")
          .frame(maxWidth: .infinity)
      }
      .buttonStyle(.bordered)
      .disabled(
        isSubmitting || !apiClient.isConnected ||
          (commentText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty &&
            selectedTags.isEmpty && draftShapes.isEmpty)
      )
    }
  }

  private var feedbackHistorySection: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text("Feedback History (\(detail?.feedback.count ?? 0))")
        .font(.headline)

      if let entries = detail?.feedback, !entries.isEmpty {
        ForEach(entries) { entry in
          VStack(alignment: .leading, spacing: 4) {
            HStack {
              Text(entry.author.isEmpty ? "unknown" : entry.author)
                .font(.caption.weight(.semibold))
              decisionPill(entry.decision)
              Spacer()
              Text(entry.at)
                .font(.caption2)
                .foregroundStyle(.secondary)
            }
            if !entry.comment.isEmpty {
              Text(entry.comment)
                .font(.subheadline)
            }
            if let shapes = entry.shapes, !shapes.isEmpty {
              Text("\(shapes.count) markup shape(s)")
                .font(.caption2)
                .foregroundStyle(.secondary)
            }
          }
          .padding(10)
          .frame(maxWidth: .infinity, alignment: .leading)
          .background(Color(.secondarySystemGroupedBackground))
          .clipShape(RoundedRectangle(cornerRadius: 10))
        }
      } else {
        Text("No feedback recorded yet.")
          .font(.caption)
          .foregroundStyle(.secondary)
      }
    }
  }

  @ViewBuilder
  private var markupSheet: some View {
    if let image = previewImages[markupPreviewIndex] {
      let target = CanvasTarget(parsing: summary.target)
      let space = CanvasCoordinateSpace.forTarget(target, imagePixelSize: image.size)
      NavigationStack {
        PixelImageAnnotatorView(
          image: image,
          coordinateSpace: space,
          existingAnnotations: [],
          draftShapes: $draftShapes
        )
        .navigationTitle("Mark Up Preview")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
          ToolbarItem(placement: .confirmationAction) {
            Button("Done") { showMarkupSheet = false }
          }
        }
      }
    }
  }

  // MARK: - Actions & Networking

  private func loadDetail() async {
    guard apiClient.isConnected else { return }
    await MainActor.run {
      isLoading = true
      errorMessage = ""
      conflictDetected = false
      if let initialBoardEntry, boardEntry == nil {
        boardEntry = initialBoardEntry
        seedBoardFields(from: initialBoardEntry)
      }
    }
    do {
      let loaded = try await apiClient.fetchProposalDetail(kind: initialSummary.kind, id: initialSummary.id)
      var resolvedBoardEntry = boardEntry ?? initialBoardEntry
      if resolvedBoardEntry == nil && apiClient.health?.boardProxy == true,
         let boardList = try? await apiClient.fetchBoardProposals() {
        resolvedBoardEntry = boardList.entries.first(where: { $0.id == initialSummary.id })
      }
      let finalBoardEntry = resolvedBoardEntry
      await MainActor.run {
        detail = loaded
        if let finalBoardEntry {
          boardEntry = finalBoardEntry
          seedBoardFields(from: finalBoardEntry)
        }
        isLoading = false
        let allPreviews = loaded.previews.isEmpty
          ? (finalBoardEntry?.previews ?? []).enumerated().map { idx, bp in
              ProposalPreviewRef(index: idx, label: bp.caption, url: bp.displayFullPath)
            }
          : loaded.previews
        if let pair = ProposalPreviewPairDetector.defaultComparisonIndices(in: allPreviews) {
          beforePreviewIndex = pair.before
          afterPreviewIndex = pair.after
          previewMode = .compare
        }
        onUpdated?(loaded.asSummary)
      }
      await loadPreviewImages(for: loaded, boardEntry: finalBoardEntry)
    } catch {
      await MainActor.run {
        isLoading = false
        errorMessage = error.localizedDescription
      }
    }
  }

  private func seedBoardFields(from entry: BoardProposalEntry) {
    guard !didSeedBoardFields else { return }
    didSeedBoardFields = true
    if let variant = entry.verdict?.selectedVariant, !variant.isEmpty {
      selectedVariantId = variant
    }
    if let tags = entry.verdict?.tags {
      selectedTags = Set(tags)
    }
    if let savedLines = entry.verdict?.storyLines, !savedLines.isEmpty {
      storyLines = [
        savedLines.count > 0 ? savedLines[0] : "",
        savedLines.count > 1 ? savedLines[1] : "",
        savedLines.count > 2 ? savedLines[2] : "",
      ]
    } else if let sb = entry.storyBeat {
      storyLines = sb.threeLines
    }
  }

  private func loadPreviewImages(for loaded: ProposalDetail, boardEntry: BoardProposalEntry?) async {
    let usesPacketPreviews = !loaded.previews.isEmpty
    let refs = usesPacketPreviews
      ? loaded.previews
      : (boardEntry?.previews ?? []).enumerated().map { idx, bp in
          ProposalPreviewRef(index: idx, label: bp.caption, url: bp.displayFullPath)
        }
    for ref in refs {
      do {
        let data: Data
        if usesPacketPreviews {
          data = try await apiClient.fetchProposalPreviewImage(kind: loaded.kind, id: loaded.id, index: ref.index)
        } else {
          data = try await apiClient.fetchBoardMedia(relativePath: ref.url)
        }
        if let image = UIImage(data: data) {
          await MainActor.run {
            previewImages[ref.index] = image
            previewErrors.removeValue(forKey: ref.index)
          }
        } else {
          await MainActor.run {
            previewErrors[ref.index] = "Invalid PNG data"
          }
        }
      } catch {
        await MainActor.run {
          previewErrors[ref.index] = error.localizedDescription
        }
      }
    }
  }

  private func updateState(_ nextState: ProposalQueueState) async {
    await MainActor.run {
      isSubmitting = true
      errorMessage = ""
      statusBanner = ""
      conflictDetected = false
    }
    do {
      let updated = try await apiClient.updateProposalState(
        kind: summary.kind,
        id: summary.id,
        state: nextState,
        expectedRevisionSha256: summary.revisionSha256
      )
      await MainActor.run {
        isSubmitting = false
        statusBanner = "Marked as \(updated.state.displayName)"
        if var current = detail {
          current.state = updated.state
          detail = current
        }
        onUpdated?(updated)
      }
    } catch {
      await MainActor.run {
        isSubmitting = false
        if case DesktopAPIClient.APIError.conflict = error {
          conflictDetected = true
        }
        errorMessage = error.localizedDescription
      }
    }
  }

  private func submitDecision(_ decision: ProposalDecision) async {
    await MainActor.run {
      isSubmitting = true
      errorMessage = ""
      statusBanner = ""
      conflictDetected = false
    }
    let trimmed = commentText.trimmingCharacters(in: .whitespacesAndNewlines)
    let tags = Array(selectedTags).sorted()
    let variantArg = selectedVariantId.isEmpty ? nil : selectedVariantId

    do {
      if apiClient.health?.boardProxy == true && draftShapes.isEmpty {
        let effectiveComment: String
        if decision == .needsChanges && trimmed.isEmpty && tags.isEmpty {
          effectiveComment = "Needs changes"
        } else {
          effectiveComment = trimmed
        }
        let verdictRes = try await apiClient.submitBoardProposalVerdict(
          id: summary.id,
          request: BoardProposalVerdictRequest(
            decision: decision.rawValue,
            comment: effectiveComment,
            tags: tags,
            selectedVariant: variantArg
          )
        )
        await MainActor.run {
          UINotificationFeedbackGenerator().notificationOccurred(decision == .approve ? .success : .warning)
          isSubmitting = false
          commentText = ""
          statusBanner = verdictRes.summary.isEmpty ? "Submitted \(decision.displayName)" : verdictRes.summary
          if var current = detail {
            if let nextState = ProposalQueueState(rawValue: verdictRes.state) {
              current.state = nextState
            }
            if decision == .approve {
              current.verdict = .approved
            } else if decision == .needsChanges {
              current.verdict = .needsChanges
            }
            current.commentCount += 1
            detail = current
            onUpdated?(current.asSummary)
          }
        }
      } else {
        let req = ProposalFeedbackRequest(
          decision: decision,
          author: "scawful",
          comment: trimmed,
          revisionSha256: summary.revisionSha256,
          shapes: draftShapes
        )
        let entry = try await apiClient.submitProposalFeedback(kind: summary.kind, id: summary.id, request: req)
        await MainActor.run {
          isSubmitting = false
          commentText = ""
          draftShapes.removeAll()
          if var current = detail {
            current.feedback.insert(entry, at: 0)
            if decision == .approve {
              current.verdict = .approved
            } else if decision == .needsChanges {
              current.verdict = .needsChanges
            }
            current.commentCount = current.feedback.count
            detail = current
            onUpdated?(current.asSummary)
          }
          statusBanner = "Submitted \(decision.displayName)"
        }
      }
      await loadDetail()
    } catch {
      await MainActor.run {
        isSubmitting = false
        if case DesktopAPIClient.APIError.conflict = error {
          conflictDetected = true
        }
        errorMessage = error.localizedDescription
      }
    }
  }

  private func saveStoryBeat() async {
    await MainActor.run {
      isSubmitting = true
      errorMessage = ""
      statusBanner = ""
    }
    let trimmed = commentText.trimmingCharacters(in: .whitespacesAndNewlines)
    let lines = [
      storyLines.count > 0 ? storyLines[0] : "",
      storyLines.count > 1 ? storyLines[1] : "",
      storyLines.count > 2 ? storyLines[2] : "",
    ]
    do {
      let res = try await apiClient.submitBoardProposalVerdict(
        id: summary.id,
        request: BoardProposalVerdictRequest(
          decision: "canon_approval",
          comment: trimmed,
          tags: Array(selectedTags).sorted(),
          selectedVariant: selectedVariantId.isEmpty ? nil : selectedVariantId,
          storyLines: lines
        )
      )
      await MainActor.run {
        UINotificationFeedbackGenerator().notificationOccurred(.success)
        isSubmitting = false
        statusBanner = res.summary.isEmpty ? "Saved Story Beat (Canon Approval)" : res.summary
      }
      await loadDetail()
    } catch {
      await MainActor.run {
        isSubmitting = false
        errorMessage = error.localizedDescription
      }
    }
  }

  private func launchPlaytest() async {
    await MainActor.run {
      isLaunchingPlaytest = true
      errorMessage = ""
      statusBanner = ""
    }
    do {
      let res = try await apiClient.launchBoardProposalPlaytest(id: summary.id)
      await MainActor.run {
        isLaunchingPlaytest = false
        statusBanner = "Launched \(res.instance)\(res.pid.map { " (PID \($0))" } ?? "")"
      }
    } catch {
      await MainActor.run {
        isLaunchingPlaytest = false
        errorMessage = error.localizedDescription
      }
    }
  }

  // MARK: - Badges

  private func statePill(_ state: ProposalQueueState) -> some View {
    ProposalStateBadge(state: state, horizontalPadding: 8, verticalPadding: 3)
  }

  @ViewBuilder
  private func verdictPill(_ verdict: ProposalVerdict) -> some View {
    if verdict != .none {
      let color: Color = verdict == .approved ? .green : .orange
      Text(verdict.displayName)
        .font(.caption2.weight(.semibold))
        .padding(.horizontal, 8)
        .padding(.vertical, 3)
        .background(color.opacity(0.16))
        .foregroundStyle(color)
        .clipShape(Capsule())
    }
  }

  private func decisionPill(_ decision: ProposalDecision) -> some View {
    let color: Color = {
      switch decision {
      case .approve: return .green
      case .needsChanges: return .orange
      case .comment: return .blue
      }
    }()
    return Text(decision.displayName)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.15))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }
}

struct ProposalV2BadgesView: View {
  let entry: BoardProposalEntry
  var showBoardTag: Bool = true

  var body: some View {
    let hasBadges = entry.staleVsLive || entry.sameBaseCand || entry.verification != nil
      || (showBoardTag && !entry.reviewBoardId.isEmpty)
    if hasBadges {
      ScrollView(.horizontal, showsIndicators: false) {
        HStack(spacing: 6) {
          if entry.staleVsLive {
            badgePill("STALE BASE", color: .orange)
          }
          if entry.sameBaseCand {
            badgePill("BASE==CAND", color: .red)
          }
          if let verification = entry.verification {
            badgePill(verification.isPassed ? "VERIFIED" : "VERIFY WARN",
                      color: verification.isPassed ? .green : .orange)
          }
          if showBoardTag && !entry.reviewBoardId.isEmpty {
            badgePill("Board ↗", color: .blue)
          }
        }
      }
    }
  }

  private func badgePill(_ text: String, color: Color) -> some View {
    Text(text)
      .font(.caption2.weight(.bold))
      .padding(.horizontal, 6)
      .padding(.vertical, 2)
      .background(color.opacity(0.16))
      .foregroundStyle(color)
      .clipShape(Capsule())
  }
}

struct ProposalQuickTagsStrip: View {
  @Binding var selectedTags: Set<String>

  var body: some View {
    ScrollView(.horizontal, showsIndicators: false) {
      HStack(spacing: 6) {
        ForEach(ProposalQuickTags.defaults, id: \.self) { tag in
          let isSelected = selectedTags.contains(tag)
          Button {
            if isSelected {
              selectedTags.remove(tag)
            } else {
              selectedTags.insert(tag)
            }
          } label: {
            Text(tag)
              .font(.caption2.weight(isSelected ? .semibold : .regular))
              .padding(.horizontal, 8)
              .padding(.vertical, 4)
              .background(isSelected ? Color.accentColor : Color.secondary.opacity(0.14))
              .foregroundStyle(isSelected ? Color.white : Color.primary)
              .clipShape(Capsule())
          }
          .buttonStyle(.plain)
        }
      }
    }
  }
}
