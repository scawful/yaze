#import "app/platform/mac_document_delegate.h"

#include <gtest/gtest.h>

namespace {
struct DocumentDelegateFixture : public ::testing::Test {
  YazeDocumentDelegate* delegate = [[YazeDocumentDelegate alloc] init];
  std::vector<std::string> opened;
  void StartEditor() {
    [delegate startOpening:[this](const std::string& path) {
      opened.push_back(path);
    }];
  }
  ~DocumentDelegateFixture() override { [delegate release]; }
};

TEST_F(DocumentDelegateFixture, ColdFinderProposalWaitsForTheEditor) {
  @autoreleasepool {
    NSString* path = @"/tmp/Quest Draft — Room 1F.yazeproposal";
    [delegate application:nil openURLs:@[[NSURL fileURLWithPath:path]]];
    EXPECT_TRUE([delegate takeStartupPath].empty());
    EXPECT_TRUE(opened.empty());
    StartEditor();
    EXPECT_EQ(opened, (std::vector<std::string>{path.fileSystemRepresentation}));
    EXPECT_TRUE([delegate takeStartupPath].empty());
  }
}

TEST_F(DocumentDelegateFixture, DashboardOpensOnlyThePublishedRevision) {
  @autoreleasepool {
    NSString* digest = [@"a" stringByPaddingToLength:64 withString:@"a" startingAtIndex:0];
    NSString* link = [@"yaze-proposal://open/" stringByAppendingString:digest];
    [delegate application:nil openURLs:@[[NSURL URLWithString:link],
        [NSURL URLWithString:[link stringByAppendingString:@"?file=/tmp/other"]],
        [NSURL URLWithString:@"yaze-proposal://open/other.yazeproposal"]]];
    EXPECT_TRUE([delegate takeStartupPath].empty());
    StartEditor();
    NSURL* cache = [NSFileManager.defaultManager URLsForDirectory:NSCachesDirectory inDomains:NSUserDomainMask].firstObject;
    NSString* file = [[cache.path stringByAppendingPathComponent:@"com.scawful.yaze.qualified/proposals"]
        stringByAppendingPathComponent:[digest stringByAppendingPathExtension:@"yazeproposal"]];
    EXPECT_EQ(opened, (std::vector<std::string>{file.fileSystemRepresentation}));
    [delegate application:nil openURLs:@[[NSURL URLWithString:link]]];
    EXPECT_EQ(opened.size(), 2u);
  }
}

TEST_F(DocumentDelegateFixture, PreservesColdProjectThenProposalOrder) {
  @autoreleasepool {
    [delegate application:nil openFiles:@[@"/tmp/Quest.yaze", @"/tmp/First.YAZEPROPOSAL", @"/tmp/Second.yazeproposal"]];
    EXPECT_EQ([delegate takeStartupPath], "/tmp/Quest.yaze");
    StartEditor();
    EXPECT_EQ(opened, (std::vector<std::string>{"/tmp/First.YAZEPROPOSAL", "/tmp/Second.yazeproposal"}));
  }
}

TEST_F(DocumentDelegateFixture, DeliversOnlySupportedLocalFilesWhileRunning) {
  @autoreleasepool {
    StartEditor();
    [delegate application:nil openURLs:@[[NSURL URLWithString:@"https://example.org/remote.yazeproposal"],
                                         [NSURL URLWithString:@"file://other-host/tmp/remote.yazeproposal"],
                                         [NSURL fileURLWithPath:@"/tmp/room.json"],
                                         [NSURL fileURLWithPath:@"/tmp/room.yazeproposal"]]];
    EXPECT_TRUE([delegate application:nil openFile:@"/tmp/Base.sfc"]);
    EXPECT_FALSE([delegate application:nil openFile:@"/tmp/proposal.json"]);
    EXPECT_EQ(opened, (std::vector<std::string>{"/tmp/room.yazeproposal", "/tmp/Base.sfc"}));
  }
}
}  // namespace
