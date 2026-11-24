// clang-format Language: Cpp
#ifndef YAZE_APP_PLATFORM_MAC_DOCUMENT_DELEGATE_H_
#define YAZE_APP_PLATFORM_MAC_DOCUMENT_DELEGATE_H_

#import <AppKit/AppKit.h>

#include <functional>
#include <string>
#include <vector>

// AppKit delivers documents on the main thread. Keep cold events in arrival
// order until the editor can queue its normal document-open action.
@interface YazeDocumentDelegate : NSObject <NSApplicationDelegate> {
 @private
  std::vector<std::string> pending_;
  std::function<void(const std::string&)> open_;
}
- (std::string)takeStartupPath;
- (void)startOpening:(std::function<void(const std::string&)>)open;
@end

#endif  // YAZE_APP_PLATFORM_MAC_DOCUMENT_DELEGATE_H_
