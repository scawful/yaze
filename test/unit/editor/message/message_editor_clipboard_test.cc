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

}  // namespace
}  // namespace yaze::editor
