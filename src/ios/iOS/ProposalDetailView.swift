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
  var onUpdated: ((ProposalSummary) -> Void)?

  @State private var detail: ProposalDetail?
  @State private var previewImages: [Int: UIImage] = [:]
  @State private var previewErrors: [Int: String] = [:]
  @State private var selectedPreviewIndex: Int = 0
  @State private var previewMode: PreviewMode = .pager
  @State private var beforePreviewIndex: Int = 0
  @State private var afterPreviewIndex: Int = 1

  @State private var isLoading = false
  @State private var isSubmitting = false
  @State private var errorMessage = ""
  @State private var conflictDetected = false
  @State private var statusBanner = ""

  @State private var commentText = ""
  @State private var showMarkupSheet = false
  @State private var draftShapes: [CanvasShape] = []
  @State private var markupPreviewIndex: Int = 0

  private var summary: ProposalSummary {
    detail?.asSummary ?? initialSummary
  }

  private var previews: [ProposalPreviewRef] {
    detail?.previews ?? []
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
    }
    .padding(12)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color(.secondarySystemGroupedBackground))
    .clipShape(RoundedRectangle(cornerRadius: 12))
  }

  private var previewSection: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text("Previews (\(previews.count))")
          .font(.headline)
        Spacer()
        if previews.count >= 2 {
          Picker("View", selection: $previewMode) {
            ForEach(PreviewMode.allCases) { mode in
              Text(mode.rawValue).tag(mode)
            }
          }
          .pickerStyle(.segmented)
          .frame(maxWidth: 210)
        }
      }

      if previews.isEmpty {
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
      } else if previewMode == .compare && previews.count >= 2 {
        VStack(spacing: 8) {
          HStack {
            Picker("Before", selection: $beforePreviewIndex) {
              ForEach(previews) { ref in
                Text(ref.label.isEmpty ? "Page \(ref.index + 1)" : ref.label).tag(ref.index)
              }
            }
            .pickerStyle(.menu)
            Spacer()
            Picker("After", selection: $afterPreviewIndex) {
              ForEach(previews) { ref in
                Text(ref.label.isEmpty ? "Page \(ref.index + 1)" : ref.label).tag(ref.index)
              }
            }
            .pickerStyle(.menu)
          }
          .font(.caption)

          BeforeAfterImageView(
            beforeImage: previewImages[beforePreviewIndex],
            afterImage: previewImages[afterPreviewIndex],
            beforeLabel: previews.first(where: { $0.index == beforePreviewIndex })?.label ?? "Before",
            afterLabel: previews.first(where: { $0.index == afterPreviewIndex })?.label ?? "After"
          )
        }
      } else {
        TabView(selection: $selectedPreviewIndex) {
          ForEach(previews) { ref in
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
        .tabViewStyle(.page(indexDisplayMode: previews.count > 1 ? .automatic : .never))
        .frame(height: 320)
      }
    }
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
          (commentText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && draftShapes.isEmpty)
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
    }
    do {
      let loaded = try await apiClient.fetchProposalDetail(kind: initialSummary.kind, id: initialSummary.id)
      await MainActor.run {
        detail = loaded
        isLoading = false
        if let pair = ProposalPreviewPairDetector.defaultComparisonIndices(in: loaded.previews) {
          beforePreviewIndex = pair.before
          afterPreviewIndex = pair.after
          previewMode = .compare
        }
        onUpdated?(loaded.asSummary)
      }
      await loadPreviewImages(for: loaded)
    } catch {
      await MainActor.run {
        isLoading = false
        errorMessage = error.localizedDescription
      }
    }
  }

  private func loadPreviewImages(for loaded: ProposalDetail) async {
    for ref in loaded.previews {
      do {
        let data = try await apiClient.fetchProposalPreviewImage(kind: loaded.kind, id: loaded.id, index: ref.index)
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
    let req = ProposalFeedbackRequest(
      decision: decision,
      author: "scawful",
      comment: trimmed,
      revisionSha256: summary.revisionSha256,
      shapes: draftShapes
    )
    do {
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

  // MARK: - Badges

  private func statePill(_ state: ProposalQueueState) -> some View {
    let color: Color = {
      switch state {
      case .queued: return .blue
      case .inReview: return .orange
      case .later: return .purple
      case .applied: return .green
      case .landed: return .teal
      case .dismissed: return .gray
      }
    }()
    return Text(state.displayName)
      .font(.caption2.weight(.semibold))
      .padding(.horizontal, 8)
      .padding(.vertical, 3)
      .background(color.opacity(0.16))
      .foregroundStyle(color)
      .clipShape(Capsule())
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
