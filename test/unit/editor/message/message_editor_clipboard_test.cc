#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "app/editor/message/message_data.h"
#include "app/editor/message/message_editor.h"
#include "rom/rom.h"

namespace yaze::editor {

// Drives the clipboard helpers without an ImGui context: the system
// clipboard is only touched by Copy()/Paste(), which wrap these helpers.
class MessageEditorClipboardTestPeer {
 public:
  static constexpr int kBaseId = 0x18D;

  static void LoadExpanded(MessageEditor& editor,
                           const std::vector<std::string>& texts) {
    editor.expanded_messages_.clear();
    editor.expanded_message_base_id_ = kBaseId;
    editor.parsed_messages_.assign(kBaseId + texts.size(), "");
    for (size_t index = 0; index < texts.size(); ++index) {
      MessageData message;
      message.ID = static_cast<int>(index);
      message.RawString = texts[index];
      message.ContentsParsed = texts[index];
      message.Data = ParseMessageToData(texts[index]);
      editor.expanded_messages_.push_back(message);
      editor.parsed_messages_[kBaseId + index] = texts[index];
    }
  }

  static void Select(MessageEditor& editor, int index, int cursor) {
    editor.current_message_index_ = index;
    editor.current_message_is_expanded_ = true;
    editor.current_message_ = editor.expanded_messages_[index];
    editor.message_text_box_.text = editor.parsed_messages_[kBaseId + index];
    editor.editor_cursor_ = cursor;
  }

  // Mirrors the text field: ImGui writes the buffer, then the editor parses.
  static void Type(MessageEditor& editor, const std::string& text) {
    editor.message_text_box_.text = text;
    editor.UpdateCurrentMessageFromText(text);
  }

  static absl::Status PasteText(MessageEditor& editor, std::string_view text) {
    return editor.PasteTextIntoCurrentMessage(text);
  }

  static const std::string& EditorText(const MessageEditor& editor) {
    return editor.message_text_box_.text;
  }

  static const MessageData& Stored(const MessageEditor& editor, int index) {
    return editor.expanded_messages_[index];
  }

  static int Cursor(const MessageEditor& editor) {
    return editor.editor_cursor_;
  }

  static bool CanUndoStack(const MessageEditor& editor) {
    return editor.undo_manager_.CanUndo();
  }

  static std::string CurrentIdLabel(const MessageEditor& editor) {
    return editor.CurrentMessageIdLabel();
  }

  static size_t ExpandedCount(const MessageEditor& editor) {
    return editor.expanded_messages_.size();
  }

  static size_t ParsedCount(const MessageEditor& editor) {
    return editor.parsed_messages_.size();
  }

  static int CurrentIndex(const MessageEditor& editor) {
    return editor.current_message_is_expanded_ ? editor.current_message_index_
                                               : -1;
  }

  static bool ExpandedDirty(const MessageEditor& editor) {
    return editor.dirty_state_.expanded_messages;
  }

  static void SetParseError(MessageEditor& editor) {
    editor.current_parse_errors_ = {"unknown command"};
  }

  static std::string BlockedReason(const MessageEditor& editor) {
    return editor.NewMessageBlockedReason();
  }

  static std::string UnsavedSummary(const MessageEditor& editor) {
    return editor.UnsavedChangesSummary();
  }

  static void MarkVanillaAndFontDirty(MessageEditor& editor) {
    editor.dirty_state_.vanilla_messages = true;
    editor.dirty_state_.font_widths = true;
  }

  static bool PassesLongLinesFilter(MessageEditor& editor, int index) {
    editor.list_review_filter_ =
        static_cast<int>(MessageEditor::ReviewListFilter::kLongLines);
    MessageEditor::MessageRow row;
    row.display_id = kBaseId + index;
    row.expanded = true;
    row.address = 0;
    return editor.RowPassesReviewFilter(row);
  }
};

namespace {

using Peer = MessageEditorClipboardTestPeer;

class MessageEditorClipboardTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::vector<uint8_t> data(0x1000, 0);
    ASSERT_TRUE(rom_.LoadFromData(data).ok());
    EditorDependencies deps;
    deps.rom = &rom_;
    editor_ = std::make_unique<MessageEditor>(&rom_, deps);
    Peer::LoadExpanded(*editor_, {"Hello", "Other"});
  }

  Rom rom_;
  std::unique_ptr<MessageEditor> editor_;
};

TEST_F(MessageEditorClipboardTest, PasteInsertsAtCursorAndUndoRestores) {
  Peer::Select(*editor_, 0, /*cursor=*/5);

  ASSERT_TRUE(Peer::PasteText(*editor_, " there").ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "Hello there");
  EXPECT_EQ(Peer::Stored(*editor_, 0).ContentsParsed, "Hello there");
  EXPECT_EQ(Peer::Stored(*editor_, 0).Data, ParseMessageToData("Hello there"));
  EXPECT_EQ(Peer::Cursor(*editor_), 11);

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "Hello");
  EXPECT_EQ(Peer::Stored(*editor_, 0).Data, ParseMessageToData("Hello"));

  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "Hello there");
  EXPECT_EQ(Peer::Stored(*editor_, 0).Data, ParseMessageToData("Hello there"));
}

TEST_F(MessageEditorClipboardTest, PasteIsItsOwnUndoStepAfterTyping) {
  Peer::Select(*editor_, 0, /*cursor=*/4);
  Peer::Type(*editor_, "Help");  // pending typing session, not yet pushed

  ASSERT_TRUE(Peer::PasteText(*editor_, "!").ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "Help!");

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "Help");
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "Hello");
  EXPECT_EQ(Peer::Stored(*editor_, 0).Data, ParseMessageToData("Hello"));
}

TEST_F(MessageEditorClipboardTest, PasteDropsCarriageReturnsAndClampsCursor) {
  Peer::Select(*editor_, 1, /*cursor=*/999);

  ASSERT_TRUE(Peer::PasteText(*editor_, "A\r\nB").ok());
  EXPECT_EQ(Peer::EditorText(*editor_), "OtherA\nB");
  EXPECT_EQ(Peer::Stored(*editor_, 1).ContentsParsed, "OtherA\nB");
  // The first message is untouched.
  EXPECT_EQ(Peer::Stored(*editor_, 0).ContentsParsed, "Hello");
}

TEST_F(MessageEditorClipboardTest, EmptyPasteIsRejectedWithoutUndoEntry) {
  Peer::Select(*editor_, 0, /*cursor=*/0);

  const absl::Status status = Peer::PasteText(*editor_, "\r");
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Peer::EditorText(*editor_), "Hello");
  EXPECT_FALSE(Peer::CanUndoStack(*editor_));
}

TEST_F(MessageEditorClipboardTest, PasteWithoutSelectedMessageFails) {
  Peer::LoadExpanded(*editor_, {});

  const absl::Status status = Peer::PasteText(*editor_, "text");
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(MessageEditorClipboardTest, CopyIdUsesDisplayIdInHex) {
  Peer::Select(*editor_, 1, /*cursor=*/0);
  EXPECT_EQ(Peer::CurrentIdLabel(*editor_), "$018E");
}

TEST_F(MessageEditorClipboardTest, NewMessageTakesNextIdAndIsSelected) {
  Peer::Select(*editor_, 0, /*cursor=*/0);

  const auto display_id = editor_->AddNewExpandedMessage();
  ASSERT_TRUE(display_id.ok()) << display_id.status();
  EXPECT_EQ(*display_id, Peer::kBaseId + 2);  // $018F after $018D, $018E
  ASSERT_EQ(Peer::ExpandedCount(*editor_), 3u);
  EXPECT_EQ(Peer::Stored(*editor_, 2).ID, 2);
  EXPECT_TRUE(Peer::Stored(*editor_, 2).Data.empty());
  // The address follows the previous message and its $7F terminator.
  EXPECT_EQ(Peer::Stored(*editor_, 2).Address,
            Peer::Stored(*editor_, 1).Address +
                static_cast<int>(Peer::Stored(*editor_, 1).Data.size()) + 1);
  EXPECT_EQ(Peer::ParsedCount(*editor_),
            static_cast<size_t>(Peer::kBaseId + 3));
  EXPECT_EQ(Peer::CurrentIndex(*editor_), 2);
  EXPECT_EQ(Peer::CurrentIdLabel(*editor_), "$018F");
  EXPECT_EQ(Peer::EditorText(*editor_), "");
  EXPECT_TRUE(Peer::ExpandedDirty(*editor_));

  // The new message is immediately editable.
  ASSERT_TRUE(Peer::PasteText(*editor_, "Fresh").ok());
  EXPECT_EQ(Peer::Stored(*editor_, 2).Data, ParseMessageToData("Fresh"));
}

TEST_F(MessageEditorClipboardTest, NewMessageUndoRemovesItAndRedoRestores) {
  Peer::Select(*editor_, 1, /*cursor=*/5);
  Peer::Type(*editor_, "Other!");  // pending typing session

  ASSERT_TRUE(editor_->AddNewExpandedMessage().ok());
  ASSERT_EQ(Peer::ExpandedCount(*editor_), 3u);

  // First undo removes only the new message and reselects the previous last.
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Peer::ExpandedCount(*editor_), 2u);
  EXPECT_EQ(Peer::ParsedCount(*editor_),
            static_cast<size_t>(Peer::kBaseId + 2));
  EXPECT_EQ(Peer::CurrentIndex(*editor_), 1);
  EXPECT_EQ(Peer::Stored(*editor_, 1).ContentsParsed, "Other!");

  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_EQ(Peer::ExpandedCount(*editor_), 3u);
  EXPECT_EQ(Peer::CurrentIndex(*editor_), 2);

  // Undo twice: the new message goes, then the typing session.
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Peer::ExpandedCount(*editor_), 2u);
  EXPECT_EQ(Peer::Stored(*editor_, 1).ContentsParsed, "Other");
}

TEST_F(MessageEditorClipboardTest, NewMessageRefusedWithoutExpandedBank) {
  Peer::LoadExpanded(*editor_, {});

  const auto display_id = editor_->AddNewExpandedMessage();
  EXPECT_EQ(display_id.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(Peer::ExpandedCount(*editor_), 0u);
  EXPECT_FALSE(Peer::CanUndoStack(*editor_));
}

TEST_F(MessageEditorClipboardTest, NewMessageRefusedWhileDraftHasParseErrors) {
  Peer::Select(*editor_, 0, /*cursor=*/0);
  Peer::SetParseError(*editor_);

  const auto display_id = editor_->AddNewExpandedMessage();
  EXPECT_EQ(display_id.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(Peer::ExpandedCount(*editor_), 2u);
  EXPECT_FALSE(Peer::CanUndoStack(*editor_));
}

TEST_F(MessageEditorClipboardTest, NewMessageRefusedWhenBankIsFull) {
  // Without a project manifest the capacity is the ROM settings range.
  const int capacity =
      GetExpandedTextDataEnd() - GetExpandedTextDataStart() + 1;
  // Usage = each message plus its $7F, plus the final $FF. Fill it exactly.
  const int filler = capacity - (5 + 1) - 1 - 1;
  ASSERT_GT(filler, 0);
  Peer::LoadExpanded(*editor_, {"Hello", std::string(filler, 'A')});
  ASSERT_EQ(editor_->CalculateExpandedBankUsage(), capacity);

  const auto display_id = editor_->AddNewExpandedMessage();
  EXPECT_EQ(display_id.status().code(), absl::StatusCode::kResourceExhausted);
  EXPECT_NE(Peer::BlockedReason(*editor_).find("full"), std::string::npos);
  EXPECT_EQ(Peer::ExpandedCount(*editor_), 2u);
  EXPECT_FALSE(Peer::CanUndoStack(*editor_));
}

TEST_F(MessageEditorClipboardTest, UnsavedSummaryNamesPendingSaves) {
  EXPECT_EQ(Peer::UnsavedSummary(*editor_), "");

  Peer::Select(*editor_, 0, 5);
  Peer::Type(*editor_, "Hello!");
  // No project source layout, so expanded edits are saved to the ROM.
  EXPECT_EQ(Peer::UnsavedSummary(*editor_),
            "Unsaved: expanded messages (Save ROM)");

  Peer::MarkVanillaAndFontDirty(*editor_);
  EXPECT_EQ(Peer::UnsavedSummary(*editor_),
            "Unsaved: expanded messages (Save ROM), vanilla messages (Save "
            "ROM), font widths (Save ROM)");
}

TEST_F(MessageEditorClipboardTest, LongLinesFilterListsOnlyOverlongMessages) {
  Peer::LoadExpanded(*editor_, {"Short line", std::string(40, 'A')});
  EXPECT_FALSE(Peer::PassesLongLinesFilter(*editor_, 0));
  EXPECT_TRUE(Peer::PassesLongLinesFilter(*editor_, 1));
}

}  // namespace
}  // namespace yaze::editor
