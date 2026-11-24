import SwiftUI
import UIKit

struct ReviewBoardDetailView: View {
  @ObservedObject var apiClient: DesktopAPIClient
  private let initialQueue: [ReviewBoardRecord]
  private var onUpdated: ((ReviewBoardRecord) -> Void)?

  @State private var activeQueue: [ReviewBoardRecord]
  @State private var currentBoardId: String
  @State private var board: ReviewBoardRecord?
  @State private var singleSelections: [String: String] = [:]
  @State private var multiSelections: [String: Set<String>] = [:]
  @State private var yesNoSelections: [String: Bool?] = [:]
  @State private var numberInputs: [String: String] = [:]
  @State private var textInputs: [String: String] = [:]
  @State private var otherInputs: [String: String] = [:]
  @State private var commentText = ""
  @State private var didSeedAnswers = false

  @State private var showDetails = false
  @State private var showMediaCompare = false
  @State private var beforeMediaIndex: Int = 0
  @State private var afterMediaIndex: Int = 1
  @State private var cachedImagesByUrl: [String: UIImage] = [:]

  @State private var isLoading = false
  @State private var isSubmitting = false
  @State private var errorMessage = ""
  @State private var statusBanner = ""

  init(
    apiClient: DesktopAPIClient,
    board: ReviewBoardRecord,
    queueBoards: [ReviewBoardRecord] = [],
    onUpdated: ((ReviewBoardRecord) -> Void)? = nil
  ) {
    self.apiClient = apiClient
    self.initialQueue = queueBoards
    self.onUpdated = onUpdated
    _activeQueue = State(initialValue: queueBoards)
    _currentBoardId = State(initialValue: board.id)
    _board = State(initialValue: board)
  }

  init(
    apiClient: DesktopAPIClient,
    boardId: String,
    onUpdated: ((ReviewBoardRecord) -> Void)? = nil
  ) {
    self.apiClient = apiClient
    self.initialQueue = []
    self.onUpdated = onUpdated
    _activeQueue = State(initialValue: [])
    _currentBoardId = State(initialValue: boardId)
  }

  private var nextWaitingBoard: ReviewBoardRecord? {
    guard !activeQueue.isEmpty else { return nil }
    let waiting = activeQueue.filter { $0.waiting && $0.id != currentBoardId }
    if let curIdx = activeQueue.firstIndex(where: { $0.id == currentBoardId }) {
      let after = activeQueue.suffix(from: activeQueue.index(after: curIdx))
        .first { $0.waiting && $0.id != currentBoardId }
      return after ?? waiting.first
    }
    return waiting.first
  }

  private var remainingWaitingCount: Int {
    activeQueue.filter { $0.waiting && $0.id != currentBoardId }.count
  }

  private func galleryItems(for board: ReviewBoardRecord) -> [BoardGalleryItem] {
    board.media.map { BoardGalleryItem(id: $0.id, relativePath: $0.url, caption: $0.caption) }
  }

  private func defaultMediaComparePair(for media: [ReviewBoardMedia]) -> (before: Int, after: Int) {
    guard media.count >= 2 else { return (0, 0) }
    let beforeKeywords = ["before", "live", "baseline"]
    let afterKeywords = ["after", "proposed", "staged"]
    let beforeIdx = media.firstIndex { item in
      let lower = item.caption.lowercased()
      return beforeKeywords.contains { lower.contains($0) }
    }
    let afterIdx = media.enumerated().first { idx, item in
      guard idx != beforeIdx else { return false }
      let lower = item.caption.lowercased()
      return afterKeywords.contains { lower.contains($0) }
    }?.offset
    let before = beforeIdx ?? 0
    let after = afterIdx ?? (before == 0 ? 1 : 0)
    return (before, after)
  }

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 16) {
        if !errorMessage.isEmpty {
          Label(errorMessage, systemImage: "exclamationmark.triangle.fill")
            .font(.caption)
            .foregroundStyle(.red)
            .padding(10)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.red.opacity(0.12))
            .clipShape(RoundedRectangle(cornerRadius: 10))
        }

        if !statusBanner.isEmpty {
          Label(statusBanner, systemImage: "checkmark.circle.fill")
            .font(.caption)
            .foregroundStyle(.green)
            .padding(10)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.green.opacity(0.12))
            .clipShape(RoundedRectangle(cornerRadius: 10))
        }

        if let board {
          if let nextBoard = nextWaitingBoard {
            HStack(spacing: 8) {
              Label("\(remainingWaitingCount) more waiting in queue", systemImage: "tray.full")
                .font(.caption.weight(.semibold))
                .foregroundStyle(.secondary)
              Spacer()
              Button("Skip →") {
                advanceToBoard(nextBoard)
              }
              .font(.caption.weight(.semibold))
              .buttonStyle(.bordered)
            }
          }
          headerCard(board)
          if !board.media.isEmpty {
            mediaSection(board)
          }
          if !board.questions.isEmpty {
            questionsSection(board)
          }
          decisionSection(board)
        } else if isLoading {
          ProgressView("Loading review board…")
            .frame(maxWidth: .infinity, alignment: .center)
            .padding(.top, 40)
        } else {
          ContentUnavailableView(
            "Review Board Unavailable",
            systemImage: "checklist",
            description: Text("Could not load details for \(currentBoardId).")
          )
        }
      }
      .padding()
    }
    .navigationTitle(board?.title ?? currentBoardId)
    .navigationBarTitleDisplayMode(.inline)
    .toolbar {
      ToolbarItem(placement: .topBarTrailing) {
        Button {
          Task { await reloadBoard() }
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
    .task(id: "\(currentBoardId)|\(apiClient.isConnected)") {
      if let board, !didSeedAnswers {
        seedAnswers(from: board)
      }
      await reloadBoard()
    }
  }

  // MARK: - Sections

  private func headerCard(_ board: ReviewBoardRecord) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      HStack(spacing: 6) {
        let priorityColor: Color = board.priority.lowercased() == "high"
          ? .red : (board.priority.lowercased() == "medium" ? .orange : .secondary)
        Text(board.priority.uppercased())
          .font(.caption2.weight(.bold))
          .padding(.horizontal, 7)
          .padding(.vertical, 2)
          .background(priorityColor.opacity(0.16))
          .foregroundStyle(priorityColor)
          .clipShape(Capsule())

        if !board.group.isEmpty {
          Text(board.group)
            .font(.caption2.weight(.medium))
            .padding(.horizontal, 7)
            .padding(.vertical, 2)
            .background(Color.secondary.opacity(0.14))
            .clipShape(Capsule())
        }

        Spacer()

        if !board.readinessTier.isEmpty {
          let tierColor: Color = {
            switch board.readinessTier.lowercased() {
            case "ready": return .green
            case "review_ready": return .blue
            default: return .red
            }
          }()
          Text(board.readinessTier.replacingOccurrences(of: "_", with: " ").uppercased())
            .font(.caption2.weight(.bold))
            .padding(.horizontal, 7)
            .padding(.vertical, 2)
            .background(tierColor.opacity(0.16))
            .foregroundStyle(tierColor)
            .clipShape(Capsule())
        }

        if board.needsReReview {
          Text("Re-Review (rev \(board.revision))")
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 7)
            .padding(.vertical, 2)
            .background(Color.purple.opacity(0.16))
            .foregroundStyle(.purple)
            .clipShape(Capsule())
        } else if board.revision > 1 {
          Text("rev \(board.revision)")
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 7)
            .padding(.vertical, 2)
            .background(Color.secondary.opacity(0.14))
            .clipShape(Capsule())
        }

        Text(board.waiting ? "Waiting" : "Answered")
          .font(.caption2.weight(.semibold))
          .padding(.horizontal, 7)
          .padding(.vertical, 2)
          .background((board.waiting ? Color.orange : Color.green).opacity(0.16))
          .foregroundStyle(board.waiting ? .orange : .green)
          .clipShape(Capsule())
      }

      Text(board.title)
        .font(.headline)

      if !board.ask.isEmpty {
        Text(board.ask)
          .font(.subheadline)
      }

      if !board.why.isEmpty {
        Text(board.why)
          .font(.caption)
          .foregroundStyle(.secondary)
      }

      if !board.details.isEmpty {
        DisclosureGroup("Technical Details (\(board.details.count))", isExpanded: $showDetails) {
          VStack(alignment: .leading, spacing: 4) {
            ForEach(board.details) { item in
              HStack(alignment: .top, spacing: 6) {
                if !item.label.isEmpty {
                  Text(item.label)
                    .font(.caption2.weight(.semibold))
                    .foregroundStyle(.secondary)
                }
                Text(item.value)
                  .font(.caption2)
                  .foregroundStyle(.primary)
              }
            }
          }
          .padding(.top, 4)
        }
        .font(.caption.weight(.semibold))
      }

      HStack(spacing: 12) {
        if !board.author.isEmpty {
          Label(board.author, systemImage: "person")
        }
        Label(board.id, systemImage: "tag")
          .lineLimit(1)
      }
      .font(.caption2)
      .foregroundStyle(.tertiary)
    }
    .padding(12)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color(.secondarySystemGroupedBackground))
    .clipShape(RoundedRectangle(cornerRadius: 12))
  }

  private func mediaSection(_ board: ReviewBoardRecord) -> some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        Text("Visuals (\(board.media.count))")
          .font(.headline)
        Spacer()
        if board.media.count >= 2 {
          Button {
            if !showMediaCompare {
              let pair = defaultMediaComparePair(for: board.media)
              beforeMediaIndex = pair.before
              afterMediaIndex = pair.after
            }
            showMediaCompare.toggle()
          } label: {
            Label("Compare", systemImage: "square.split.2x1")
              .font(.caption.weight(.semibold))
          }
          .buttonStyle(.borderedProminent)
          .tint(showMediaCompare ? .accentColor : .secondary)
        }
      }

      if showMediaCompare && board.media.count >= 2 {
        let clampedBefore = max(0, min(beforeMediaIndex, board.media.count - 1))
        let clampedAfter = max(0, min(afterMediaIndex, board.media.count - 1))
        VStack(spacing: 8) {
          HStack {
            Picker("Before", selection: $beforeMediaIndex) {
              ForEach(Array(board.media.enumerated()), id: \.offset) { idx, item in
                Text("\(idx + 1). \(item.caption)").tag(idx)
              }
            }
            .pickerStyle(.menu)
            Spacer()
            Picker("After", selection: $afterMediaIndex) {
              ForEach(Array(board.media.enumerated()), id: \.offset) { idx, item in
                Text("\(idx + 1). \(item.caption)").tag(idx)
              }
            }
            .pickerStyle(.menu)
          }
          .font(.caption)

          BeforeAfterImageView(
            beforeImage: cachedImagesByUrl[board.media[clampedBefore].url],
            afterImage: cachedImagesByUrl[board.media[clampedAfter].url],
            beforeLabel: board.media[clampedBefore].caption,
            afterLabel: board.media[clampedAfter].caption
          )
        }
      } else {
        let items = galleryItems(for: board)
        ScrollView(.horizontal, showsIndicators: false) {
          HStack(spacing: 12) {
            ForEach(Array(board.media.enumerated()), id: \.element.id) { idx, item in
              VStack(alignment: .leading, spacing: 6) {
                BoardRemoteImageView(
                  apiClient: apiClient,
                  relativePath: item.url,
                  caption: item.caption,
                  pixelArt: true,
                  enableLightbox: true,
                  galleryItems: items,
                  galleryIndex: idx,
                  onLoaded: { img in
                    cachedImagesByUrl[item.url] = img
                  }
                )
                .frame(width: 240, height: 210)

                Text("\(idx + 1). \(item.caption)")
                  .font(.caption2)
                  .foregroundStyle(.secondary)
                  .lineLimit(2)
                  .frame(width: 240, alignment: .leading)
              }
            }
          }
        }
      }
    }
  }

  private func questionsSection(_ board: ReviewBoardRecord) -> some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("Questions (\(board.questions.count))")
        .font(.headline)

      ForEach(board.questions) { question in
        questionCard(question, media: board.media)
      }
    }
  }

  private func questionCard(_ question: ReviewBoardQuestion, media: [ReviewBoardMedia]) -> some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack(alignment: .top, spacing: 6) {
        Text(question.prompt)
          .font(.subheadline.weight(.semibold))
        Spacer()
        if question.required {
          Text("Required")
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background(Color.orange.opacity(0.16))
            .foregroundStyle(.orange)
            .clipShape(Capsule())
        }
      }

      switch question.kind {
      case .single:
        VStack(spacing: 8) {
          ForEach(question.options) { opt in
            let isSelected = singleSelections[question.id] == opt.id
            optionRow(option: opt, media: media, isSelected: isSelected, isMulti: false) {
              singleSelections[question.id] = isSelected ? "" : opt.id
            }
          }
        }
      case .multi:
        VStack(spacing: 8) {
          let selected = multiSelections[question.id] ?? []
          ForEach(question.options) { opt in
            let isSelected = selected.contains(opt.id)
            optionRow(option: opt, media: media, isSelected: isSelected, isMulti: true) {
              var next = selected
              if isSelected {
                next.remove(opt.id)
              } else {
                next.insert(opt.id)
              }
              multiSelections[question.id] = next
            }
          }
        }
      case .yesNo:
        Picker(
          "Answer",
          selection: Binding<Int>(
            get: {
              switch yesNoSelections[question.id] ?? nil {
              case .some(true): return 1
              case .some(false): return 2
              case .none: return 0
              }
            },
            set: { newVal in
              yesNoSelections[question.id] = newVal == 1 ? .some(true) : (newVal == 2 ? .some(false) : .none)
            }
          )
        ) {
          Text("Unset").tag(0)
          Text("Yes").tag(1)
          Text("No").tag(2)
        }
        .pickerStyle(.segmented)
      case .number:
        VStack(alignment: .leading, spacing: 4) {
          TextField(
            question.placeholder.isEmpty ? "Enter number…" : question.placeholder,
            text: Binding(
              get: { numberInputs[question.id] ?? "" },
              set: { numberInputs[question.id] = $0 }
            )
          )
          .keyboardType(.decimalPad)
          .textFieldStyle(.roundedBorder)
          if question.min != nil || question.max != nil {
            Text("Range: \(question.min.map { String(format: "%g", $0) } ?? "−∞") to \(question.max.map { String(format: "%g", $0) } ?? "∞")")
              .font(.caption2)
              .foregroundStyle(.secondary)
          }
        }
      case .text:
        TextEditor(
          text: Binding(
            get: { textInputs[question.id] ?? "" },
            set: { textInputs[question.id] = $0 }
          )
        )
        .frame(minHeight: 72)
        .padding(4)
        .background(Color(.systemBackground))
        .clipShape(RoundedRectangle(cornerRadius: 8))
      }

      if question.allowOther || (question.kind != .text && question.options.isEmpty) {
        TextField(
          question.placeholder.isEmpty ? "Other / extra notes…" : question.placeholder,
          text: Binding(
            get: { otherInputs[question.id] ?? "" },
            set: { otherInputs[question.id] = $0 }
          )
        )
        .textFieldStyle(.roundedBorder)
        .font(.caption)
      }
    }
    .padding(12)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color(.secondarySystemGroupedBackground))
    .clipShape(RoundedRectangle(cornerRadius: 12))
  }

  private func optionRow(
    option: ReviewBoardOption,
    media: [ReviewBoardMedia],
    isSelected: Bool,
    isMulti: Bool,
    action: @escaping () -> Void
  ) -> some View {
    Button(action: action) {
      HStack(alignment: .top, spacing: 10) {
        Image(systemName: isMulti
          ? (isSelected ? "checkmark.square.fill" : "square")
          : (isSelected ? "largecircle.fill.circle" : "circle"))
          .foregroundStyle(isSelected ? Color.accentColor : Color.secondary)
          .padding(.top, 2)

        VStack(alignment: .leading, spacing: 3) {
          HStack(spacing: 6) {
            Text(option.label)
              .font(.subheadline.weight(isSelected ? .semibold : .regular))
              .foregroundStyle(.primary)
              .multilineTextAlignment(.leading)
            if option.recommended {
              Text("Recommended")
                .font(.caption2.weight(.semibold))
                .padding(.horizontal, 6)
                .padding(.vertical, 1)
                .background(Color.green.opacity(0.16))
                .foregroundStyle(.green)
                .clipShape(Capsule())
            }
          }
          if !option.detail.isEmpty {
            Text(option.detail)
              .font(.caption)
              .foregroundStyle(.secondary)
              .multilineTextAlignment(.leading)
          }
        }

        Spacer(minLength: 4)

        if let mediaIdx = option.media, media.indices.contains(mediaIdx) {
          let item = media[mediaIdx]
          let allItems = media.map { BoardGalleryItem(id: $0.id, relativePath: $0.url, caption: $0.caption) }
          BoardRemoteImageView(
            apiClient: apiClient,
            relativePath: item.url,
            caption: item.caption,
            pixelArt: true,
            enableLightbox: true,
            galleryItems: allItems,
            galleryIndex: mediaIdx,
            onLoaded: { img in
              cachedImagesByUrl[item.url] = img
            }
          )
          .frame(width: 56, height: 56)
        }
      }
      .padding(10)
      .frame(maxWidth: .infinity, alignment: .leading)
      .background(isSelected ? Color.accentColor.opacity(0.1) : Color(.systemBackground))
      .clipShape(RoundedRectangle(cornerRadius: 10))
      .overlay(
        RoundedRectangle(cornerRadius: 10)
          .stroke(isSelected ? Color.accentColor : Color.secondary.opacity(0.2), lineWidth: isSelected ? 1.5 : 1)
      )
    }
    .buttonStyle(.plain)
  }

  private func decisionSection(_ board: ReviewBoardRecord) -> some View {
    VStack(alignment: .leading, spacing: 10) {
      Text("Feedback & Submit")
        .font(.headline)

      TextEditor(text: $commentText)
        .frame(minHeight: 80)
        .padding(6)
        .background(Color(.secondarySystemGroupedBackground))
        .clipShape(RoundedRectangle(cornerRadius: 10))
        .overlay(
          RoundedRectangle(cornerRadius: 10)
            .stroke(Color.secondary.opacity(0.25), lineWidth: 1)
        )

      HStack(spacing: 10) {
        Button {
          Task { await submit(decision: "needs_changes", for: board, advanceAfter: false) }
        } label: {
          Label("Needs Changes", systemImage: "exclamationmark.bubble.fill")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)
        .tint(.orange)
        .disabled(isSubmitting || !apiClient.isConnected)

        Button {
          Task { await submit(decision: "looks_good", for: board, advanceAfter: false) }
        } label: {
          Label("Looks Good", systemImage: "checkmark.circle.fill")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.borderedProminent)
        .tint(.green)
        .disabled(isSubmitting || !apiClient.isConnected)
      }

      if nextWaitingBoard != nil {
        Button {
          Task { await submit(decision: "looks_good", for: board, advanceAfter: true) }
        } label: {
          Label("Looks Good & Next Waiting", systemImage: "forward.fill")
            .frame(maxWidth: .infinity)
        }
        .buttonStyle(.bordered)
        .tint(.green)
        .disabled(isSubmitting || !apiClient.isConnected)
      }
    }
  }

  // MARK: - Data & Submit

  private func reloadBoard() async {
    guard apiClient.isConnected else { return }
    let targetId = currentBoardId
    await MainActor.run {
      isLoading = true
      errorMessage = ""
    }
    do {
      let fetched = try await apiClient.fetchReviewBoard(id: targetId)
      await MainActor.run {
        guard currentBoardId == targetId else { return }
        board = fetched
        isLoading = false
        if !didSeedAnswers {
          seedAnswers(from: fetched)
        }
      }
    } catch {
      await MainActor.run {
        guard currentBoardId == targetId else { return }
        isLoading = false
        if board == nil {
          errorMessage = error.localizedDescription
        }
      }
    }
  }

  private func advanceToBoard(_ next: ReviewBoardRecord) {
    singleSelections.removeAll()
    multiSelections.removeAll()
    yesNoSelections.removeAll()
    numberInputs.removeAll()
    textInputs.removeAll()
    otherInputs.removeAll()
    commentText = ""
    cachedImagesByUrl.removeAll()
    showMediaCompare = false
    showDetails = false
    errorMessage = ""
    didSeedAnswers = false
    currentBoardId = next.id
    board = next
    seedAnswers(from: next)
  }

  private func seedAnswers(from board: ReviewBoardRecord) {
    didSeedAnswers = true
    commentText = board.feedback.comment
    for q in board.questions {
      guard let ans = board.feedback.answers[q.id] else { continue }
      if let other = ans.other, !other.isEmpty {
        otherInputs[q.id] = other
      }
      switch q.kind {
      case .single:
        singleSelections[q.id] = ans.stringValue ?? ""
      case .multi:
        multiSelections[q.id] = Set(ans.multiValue ?? [])
      case .yesNo:
        yesNoSelections[q.id] = ans.boolValue
      case .number:
        if let num = ans.numberValue {
          numberInputs[q.id] = String(format: "%g", num)
        } else if let str = ans.stringValue {
          numberInputs[q.id] = str
        }
      case .text:
        textInputs[q.id] = ans.stringValue ?? ""
      }
    }
    if board.media.count >= 2 {
      beforeMediaIndex = 0
      afterMediaIndex = 1
    }
  }

  private func collectAnswers(for board: ReviewBoardRecord) throws -> [String: ReviewBoardAnswer] {
    var result: [String: ReviewBoardAnswer] = [:]
    for q in board.questions {
      let other = (otherInputs[q.id] ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
      let otherOpt = other.isEmpty ? nil : other
      var answer: ReviewBoardAnswer?

      switch q.kind {
      case .single:
        let val = (singleSelections[q.id] ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if !val.isEmpty || otherOpt != nil {
          answer = ReviewBoardAnswer(stringValue: val, other: otherOpt)
        }
      case .multi:
        let vals = Array(multiSelections[q.id] ?? []).sorted()
        if !vals.isEmpty || otherOpt != nil {
          answer = ReviewBoardAnswer(multiValue: vals, other: otherOpt)
        }
      case .yesNo:
        let val = yesNoSelections[q.id] ?? nil
        if let val {
          answer = ReviewBoardAnswer(boolValue: val, other: otherOpt)
        } else if otherOpt != nil {
          answer = ReviewBoardAnswer(other: otherOpt)
        }
      case .number:
        let raw = (numberInputs[q.id] ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if !raw.isEmpty {
          guard let num = Double(raw) else {
            throw NSError(
              domain: "ReviewBoard",
              code: 1,
              userInfo: [NSLocalizedDescriptionKey: "Enter a valid number for: \(q.prompt)"]
            )
          }
          answer = ReviewBoardAnswer(numberValue: num, other: otherOpt)
        } else if otherOpt != nil {
          answer = ReviewBoardAnswer(other: otherOpt)
        }
      case .text:
        let raw = (textInputs[q.id] ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if !raw.isEmpty || otherOpt != nil {
          answer = ReviewBoardAnswer(stringValue: raw, other: otherOpt)
        }
      }

      if let answer, answer.hasContent {
        result[q.id] = answer
      }
    }
    return result
  }

  private func submit(decision: String, for board: ReviewBoardRecord, advanceAfter: Bool) async {
    let trimmedComment = commentText.trimmingCharacters(in: .whitespacesAndNewlines)
    await MainActor.run {
      isSubmitting = true
      errorMessage = ""
      statusBanner = ""
    }

    do {
      let answers = try collectAnswers(for: board)
      if decision == "looks_good" {
        for q in board.questions where q.required {
          if answers[q.id]?.hasContent != true {
            throw NSError(
              domain: "ReviewBoard",
              code: 2,
              userInfo: [NSLocalizedDescriptionKey: "Please answer required question: \(q.prompt)"]
            )
          }
        }
      } else if decision == "needs_changes" && trimmedComment.isEmpty && answers.isEmpty {
        throw NSError(
          domain: "ReviewBoard",
          code: 3,
          userInfo: [NSLocalizedDescriptionKey: "Add a comment or answer when requesting changes."]
        )
      }

      let response = try await apiClient.submitReviewBoardFeedback(
        id: board.id,
        request: ReviewBoardFeedbackRequest(
          decision: decision,
          comment: trimmedComment,
          answers: answers
        )
      )
      await MainActor.run {
        UINotificationFeedbackGenerator().notificationOccurred(
          decision == "looks_good" ? .success : .warning
        )
        self.board = response.board
        if let idx = self.activeQueue.firstIndex(where: { $0.id == response.board.id }) {
          self.activeQueue[idx] = response.board
        }
        self.statusBanner = response.summary.isEmpty ? "Saved feedback" : response.summary
        self.isSubmitting = false
        onUpdated?(response.board)
        if advanceAfter, let nextBoard = self.nextWaitingBoard {
          advanceToBoard(nextBoard)
        }
      }
    } catch {
      await MainActor.run {
        self.errorMessage = error.localizedDescription
        self.isSubmitting = false
      }
    }
  }
}
