#import "app/platform/mac_document_delegate.h"

#include <algorithm>
#include <filesystem>
#include <utility>

namespace {
std::string Extension(const std::string& path) {
  std::string ext = std::filesystem::path(path).extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
    return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
  });
  return ext;
}
}  // namespace

@implementation YazeDocumentDelegate

- (BOOL)application:(NSApplication*)application openFile:(NSString*)filename {
  const char* bytes = filename.fileSystemRepresentation;
  if (!bytes || !*bytes) return NO;
  std::string path(bytes);
  const auto ext = Extension(path);
  if (ext != ".yazeproposal" && ext != ".yazeproj" && ext != ".yaze" &&
      ext != ".zsproj" && ext != ".sfc" && ext != ".smc") return NO;
  if (open_) {
    open_(path);
  } else {
    pending_.push_back(std::move(path));
  }
  return YES;
}

- (void)application:(NSApplication*)application openFiles:(NSArray<NSString*>*)files {
  BOOL accepted = NO;
  for (NSString* path in files) {
    if ([self application:application openFile:path]) accepted = YES;
  }
  [application replyToOpenOrPrint:accepted ? NSApplicationDelegateReplySuccess
                                         : NSApplicationDelegateReplyFailure];
}

- (void)application:(NSApplication*)application openURLs:(NSArray<NSURL*>*)urls {
  for (NSURL* url in urls) {
    if (url.isFileURL && (url.host.length == 0 || [url.host caseInsensitiveCompare:@"localhost"] == NSOrderedSame)) {
      [self application:application openFile:url.path];
    } else if ([url.scheme isEqualToString:@"yaze-proposal"]) {
      // Dashboard URLs identify one published document, never a URL-supplied path.
      NSString* digest = url.lastPathComponent;
      if (digest.length != 64 ||
          [digest rangeOfCharacterFromSet:[[NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"] invertedSet]].location != NSNotFound ||
          ![url.absoluteString isEqualToString:[@"yaze-proposal://open/" stringByAppendingString:digest]]) continue;
      NSURL* cache = [NSFileManager.defaultManager URLsForDirectory:NSCachesDirectory
                                                          inDomains:NSUserDomainMask].firstObject;
      NSURL* folder = [cache URLByAppendingPathComponent:@"com.scawful.yaze.qualified/proposals" isDirectory:YES];
      NSString* name = [digest stringByAppendingPathExtension:@"yazeproposal"];
      [self application:application openFile:[folder URLByAppendingPathComponent:name].path];
    }
  }
}

- (std::string)takeStartupPath {
  // A proposal selects an item inside a project. Open it after editor
  // initialization; ROM/project startup handling is allowed to run first.
  if (pending_.empty() || Extension(pending_.front()) == ".yazeproposal") {
    return {};
  }
  auto first = std::move(pending_.front());
  pending_.erase(pending_.begin());
  return first;
}

- (void)startOpening:(std::function<void(const std::string&)>)open {
  open_ = std::move(open);
  auto files = std::move(pending_);
  for (const auto& file : files) open_(file);
}

@end
