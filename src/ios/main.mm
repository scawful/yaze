// yaze iOS Application
// Uses SDL2 and ImGui
//
// This file implements the iOS-specific entry point and UI management for yaze.
// It integrates with the modern Controller API and EditorManager infrastructure.
//
// Key components:
// - AppViewController: Main view controller managing the MTKView and Controller lifecycle
// - AppDelegate: iOS app lifecycle management and document picker integration
// - Touch gesture handlers: Maps iOS gestures to ImGui input events
//
// Updated to use:
// - Modern Controller::OnEntry/OnLoad/DoRender API
// - EditorManager for ROM management (no SharedRom singleton)
// - Proper SDL2 initialization for iOS
// - Updated ImGui backends (SDL2 renderer, not Metal directly)

#import <Foundation/Foundation.h>

#if TARGET_OS_OSX
#import <Cocoa/Cocoa.h>
#else
#import <UIKit/UIKit.h>
#endif

#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#if !TARGET_OS_OSX
#import "yaze-Swift.h"
#import "iOS/YazeIOSBridge.h"
#endif

#include <string>
#include <vector>
#include <algorithm>

#include "app/controller.h"
#include "app/application.h"
#include "app/platform/app_delegate.h"
#include "app/platform/font_loader.h"
#include "app/platform/ios/ios_host.h"
#include "app/platform/ios/ios_platform_state.h"
#include "app/platform/window.h"
#include "rom/rom.h"

#include "app/platform/sdl_compat.h"

#ifdef main
#undef main
#endif

#include "app/platform/view_controller.h"
#include "imgui/backends/imgui_impl_sdl2.h"
#include "imgui/backends/imgui_impl_sdlrenderer2.h"
#include "imgui/imgui.h"

namespace {
yaze::ios::IOSHost g_ios_host;
}  // namespace

// ----------------------------------------------------------------------------
// AppViewController
// ----------------------------------------------------------------------------

#if !TARGET_OS_OSX
// SwiftUI's clear hosting view is otherwise eligible for every canvas hit.
// Sheets and popovers have their own presentation surfaces.
@interface YazeOverlayContainer : UIView
@end
@implementation YazeOverlayContainer
- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent *)event {
  const CGFloat top = yaze::platform::ios::GetOverlayTopInset();
  if ([YazeIOSBridge tabletCanvasActive] && top > 0 && point.y >= top &&
      ![[YazeIOSBridge currentEditorType] isEqualToString:@"Palette"]) return NO;
  return [super pointInside:point withEvent:event];
}
@end
#endif

@interface AppViewController ()
@property(nonatomic, strong) UIViewController *overlayController;
- (void)queueOpenURL:(NSURL *)url;
@end

@implementation AppViewController {
  yaze::AppConfig app_config_;
  bool host_initialized_;
  UITouch *primary_touch_;
#if !TARGET_OS_OSX
  UIPanGestureRecognizer *canvasPan_;
  UITapGestureRecognizer *canvasTap_;
  CGSize canvasBounds_;
  BOOL suppressFingerTap_;
#endif
  NSURL *pending_open_url_;
  NSURL *security_scoped_url_;
  BOOL security_scope_granted_;
  float previous_pinch_scale_;
  float pinch_velocity_;       // Smoothed pinch velocity for zoom
}

- (instancetype)initWithNibName:(nullable NSString *)nibNameOrNil
                         bundle:(nullable NSBundle *)nibBundleOrNil {
  self = [super initWithNibName:nibNameOrNil bundle:nibBundleOrNil];

  _device = MTLCreateSystemDefaultDevice();
  _commandQueue = [_device newCommandQueue];

  if (!self.device) {
    NSLog(@"Metal is not supported");
    abort();
  }

  // Initialize SDL for iOS
  SDL_SetMainReady();
#if TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR
  SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "ambient");
  if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
    NSLog(@"SDL_Init failed: %s", SDL_GetError());
  }
#endif
#if TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR
  SDL_iOSSetEventPump(SDL_TRUE);
#endif
  
  // Parse command line arguments safely without treating -Flag <value> pairs as ROM paths.
  std::string rom_filename = "";
  NSArray<NSString *> *launchArgs = NSProcessInfo.processInfo.arguments;
  for (NSUInteger i = 1; i < launchArgs.count; i++) {
    NSString *arg = launchArgs[i];
    if ([arg hasPrefix:@"-"]) {
      if (i + 1 < launchArgs.count && ![launchArgs[i + 1] hasPrefix:@"-"]) {
        i++;
      }
      continue;
    }
    NSString *ext = arg.pathExtension.lowercaseString;
    BOOL looksLikeRomOrProject =
        [ext isEqualToString:@"sfc"] || [ext isEqualToString:@"smc"] ||
        [ext isEqualToString:@"yaze"] || [ext isEqualToString:@"yazeproj"] ||
        [[NSFileManager defaultManager] fileExistsAtPath:arg];
    if (looksLikeRomOrProject) {
      rom_filename = [arg UTF8String];
      break;
    }
  }
  
#if TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR
  SDL_iOSSetEventPump(SDL_FALSE);
#endif

  // Enable native IME
  SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");

  // Initialize Application singleton
  yaze::AppConfig config;
  config.rom_file = rom_filename;
  app_config_ = config;
  host_initialized_ = false;
  previous_pinch_scale_ = 1.0f;

  // Setup gesture recognizers
  _hoverGestureRecognizer =
      [[UIHoverGestureRecognizer alloc] initWithTarget:self action:@selector(HoverGesture:)];
  _hoverGestureRecognizer.cancelsTouchesInView = NO;
  _hoverGestureRecognizer.delegate = self;
  [self.view addGestureRecognizer:_hoverGestureRecognizer];

  _pinchRecognizer = [[UIPinchGestureRecognizer alloc] initWithTarget:self
                                                               action:@selector(HandlePinch:)];
  _pinchRecognizer.cancelsTouchesInView = NO;
  _pinchRecognizer.delegate = self;
  [self.view addGestureRecognizer:_pinchRecognizer];

  _longPressRecognizer =
      [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(handleLongPress:)];
  _longPressRecognizer.cancelsTouchesInView = NO;
  _longPressRecognizer.delegate = self;
  [self.view addGestureRecognizer:_longPressRecognizer];

  _twoFingerPanRecognizer =
      [[UIPanGestureRecognizer alloc] initWithTarget:self
                                              action:@selector(HandleTwoFingerPan:)];
  _twoFingerPanRecognizer.minimumNumberOfTouches = 2;
  _twoFingerPanRecognizer.maximumNumberOfTouches = 2;
  _twoFingerPanRecognizer.cancelsTouchesInView = NO;
  _twoFingerPanRecognizer.delegate = self;
  [self.view addGestureRecognizer:_twoFingerPanRecognizer];

  if (@available(iOS 9.0, *)) {
    NSArray<NSNumber *> *directTouches = @[ @(UITouchTypeDirect) ];
    _pinchRecognizer.allowedTouchTypes = directTouches;
    _longPressRecognizer.allowedTouchTypes = directTouches;
    _twoFingerPanRecognizer.allowedTouchTypes = directTouches;
  }

  canvasPan_ = [[UIPanGestureRecognizer alloc] initWithTarget:self
      action:@selector(HandleTwoFingerPan:)];
  canvasPan_.maximumNumberOfTouches = 1;
  canvasPan_.allowedTouchTypes = @[ @(UITouchTypeDirect) ];
  canvasPan_.delegate = self;
  [self.view addGestureRecognizer:canvasPan_];
  canvasTap_ = [[UITapGestureRecognizer alloc] initWithTarget:self
      action:@selector(handleCanvasTap:)];
  canvasTap_.allowedTouchTypes = @[ @(UITouchTypeDirect) ];
  canvasTap_.delegate = self;
  [canvasTap_ requireGestureRecognizerToFail:canvasPan_];
  [canvasTap_ requireGestureRecognizerToFail:_pinchRecognizer];
  [canvasTap_ requireGestureRecognizerToFail:_twoFingerPanRecognizer];
  [self.view addGestureRecognizer:canvasTap_];

  // Three-finger swipe left → Undo (iOS 13+ convention)
  UISwipeGestureRecognizer *threeFingerSwipeLeft =
      [[UISwipeGestureRecognizer alloc] initWithTarget:self
                                                action:@selector(handleThreeFingerSwipeLeft:)];
  threeFingerSwipeLeft.numberOfTouchesRequired = 3;
  threeFingerSwipeLeft.direction = UISwipeGestureRecognizerDirectionLeft;
  threeFingerSwipeLeft.cancelsTouchesInView = NO;
  threeFingerSwipeLeft.delegate = self;
  [self.view addGestureRecognizer:threeFingerSwipeLeft];

  // Three-finger swipe right → Redo
  UISwipeGestureRecognizer *threeFingerSwipeRight =
      [[UISwipeGestureRecognizer alloc] initWithTarget:self
                                                action:@selector(handleThreeFingerSwipeRight:)];
  threeFingerSwipeRight.numberOfTouchesRequired = 3;
  threeFingerSwipeRight.direction = UISwipeGestureRecognizerDirectionRight;
  threeFingerSwipeRight.cancelsTouchesInView = NO;
  threeFingerSwipeRight.delegate = self;
  [self.view addGestureRecognizer:threeFingerSwipeRight];

  // Left-edge swipe → Toggle panel sidebar
  UIScreenEdgePanGestureRecognizer *edgeSwipe =
      [[UIScreenEdgePanGestureRecognizer alloc] initWithTarget:self
                                                        action:@selector(handleEdgeSwipe:)];
  edgeSwipe.edges = UIRectEdgeLeft;
  edgeSwipe.delegate = self;
  [self.view addGestureRecognizer:edgeSwipe];

  pinch_velocity_ = 0.0f;

  return self;
}

- (MTKView *)mtkView {
  return (MTKView *)self.view;
}

- (void)loadView {
  self.view = [[MTKView alloc] initWithFrame:CGRectMake(0, 0, 1200, 720)];
}

- (void)viewDidLoad {
  [super viewDidLoad];

  self.view.multipleTouchEnabled = YES;
  [[NSNotificationCenter defaultCenter] addObserver:self
      selector:@selector(interruptCanvasGesture:)
      name:UIApplicationWillResignActiveNotification object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
      selector:@selector(releaseTabletPointer:)
      name:@"YazeReleaseTabletPointer" object:nil];

  self.mtkView.device = self.device;
  self.mtkView.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
  self.mtkView.clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
  self.mtkView.framebufferOnly = NO;
  self.mtkView.delegate = self;

  if (!host_initialized_) {
    g_ios_host.SetMetalView((__bridge void *)self.view);
    yaze::ios::IOSHostConfig host_config;
    host_config.app_config = app_config_;
    auto status = g_ios_host.Initialize(host_config);
    if (!status.ok()) {
      NSLog(@"Failed to initialize iOS host: %s",
            std::string(status.message()).c_str());
      abort();
    }

    self.controller = yaze::Application::Instance().GetController();
    if (!self.controller) {
      NSLog(@"Failed to initialize application controller");
      abort();
    }
    host_initialized_ = true;
  }

  [self attachSwiftUIOverlayIfNeeded];

  // If the app was launched by opening a document (Files app), we may have been
  // handed a URL before the host/controller existed. Open it now that the host
  // is initialized.
  if (pending_open_url_) {
    [self queueOpenURL:pending_open_url_];
    pending_open_url_ = nil;
  }
}

#if TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR
- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [self becomeFirstResponder];
}

- (BOOL)canBecomeFirstResponder {
  return YES;
}

// UIKeyInput protocol — bridges the iOS software keyboard to ImGui.
- (BOOL)hasText {
  return YES;
}

- (void)insertText:(NSString *)text {
  ImGuiIO &io = ImGui::GetIO();
  const char *utf8 = [text UTF8String];
  if (utf8) {
    io.AddInputCharactersUTF8(utf8);
  }
}

- (void)deleteBackward {
  ImGuiIO &io = ImGui::GetIO();
  io.AddKeyEvent(ImGuiKey_Backspace, true);
  io.AddKeyEvent(ImGuiKey_Backspace, false);
}

- (UITextInputMode *)textInputMode {
  // Use default input mode (full keyboard)
  return [UITextInputMode currentInputMode];
}

- (void)postOverlayCommand:(NSString *)command {
  if (!command || command.length == 0) {
    return;
  }
  [[NSNotificationCenter defaultCenter]
      postNotificationName:@"yaze.overlay.command"
                    object:nil
                  userInfo:@{@"command": command}];
}

- (void)handleShowMenuCommand:(id)sender {
  [self postOverlayCommand:@"show_menu"];
}

- (void)handleOpenRomCommand:(id)sender {
  [self postOverlayCommand:@"open_rom"];
}

- (void)handleOpenProjectCommand:(id)sender {
  [self postOverlayCommand:@"open_project"];
}

- (void)handleShowProjectBrowserCommand:(id)sender {
  [self postOverlayCommand:@"show_project_browser"];
}

- (void)handleShowOracleToolsCommand:(id)sender {
  [self postOverlayCommand:@"show_oracle_tools"];
}

- (void)handleShowPanelBrowserCommand:(id)sender {
  [self postOverlayCommand:@"show_panel_browser"];
}

- (void)handleShowCommandPaletteCommand:(id)sender {
  [self postOverlayCommand:@"show_command_palette"];
}

- (void)handleOpenSettingsCommand:(id)sender {
  [self postOverlayCommand:@"open_settings"];
}

- (void)handleOpenAiCommand:(id)sender {
  [self postOverlayCommand:@"open_ai"];
}

- (void)handleOpenBuildCommand:(id)sender {
  [self postOverlayCommand:@"open_build"];
}

- (void)handleOpenFilesCommand:(id)sender {
  [self postOverlayCommand:@"open_files"];
}

- (void)handleHideOverlayCommand:(id)sender {
  [self postOverlayCommand:@"hide_overlay"];
}

- (UIKeyCommand *)yazeKeyCommandWithTitle:(NSString *)title
                                imageName:(NSString *)imageName
                                    input:(NSString *)input
                            modifierFlags:(UIKeyModifierFlags)flags
                                   action:(SEL)action {
  UIKeyCommand *command = nil;
  if (@available(iOS 13.0, *)) {
    UIImage *image = imageName.length > 0 ? [UIImage systemImageNamed:imageName] : nil;
    command = [UIKeyCommand commandWithTitle:title
                                       image:image
                                      action:action
                                       input:input
                               modifierFlags:flags
                                propertyList:nil];
    command.discoverabilityTitle = title;
  } else {
    command = [UIKeyCommand keyCommandWithInput:input
                                  modifierFlags:flags
                                         action:action];
    command.discoverabilityTitle = title;
  }
  return command;
}

- (NSArray<UIKeyCommand *> *)keyCommands {
  if (@available(iOS 13.0, *)) {
    UIKeyCommand *menu =
        [self yazeKeyCommandWithTitle:@"Yaze Menu"
                            imageName:@"line.3.horizontal"
                                input:@"M"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowMenuCommand:)];
    UIKeyCommand *openRom =
        [self yazeKeyCommandWithTitle:@"Open ROM"
                            imageName:@"folder"
                                input:@"O"
                        modifierFlags:UIKeyModifierCommand
                               action:@selector(handleOpenRomCommand:)];
    UIKeyCommand *openProject =
        [self yazeKeyCommandWithTitle:@"Open Project"
                            imageName:@"folder.badge.person.crop"
                                input:@"O"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleOpenProjectCommand:)];
    UIKeyCommand *projectBrowser =
        [self yazeKeyCommandWithTitle:@"Projects"
                            imageName:@"folder.badge.gearshape"
                                input:@"J"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowProjectBrowserCommand:)];
    UIKeyCommand *oracleTools =
        [self yazeKeyCommandWithTitle:@"Oracle Tools"
                            imageName:@"wand.and.stars"
                                input:@"T"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowOracleToolsCommand:)];
    UIKeyCommand *panelBrowser =
        [self yazeKeyCommandWithTitle:@"Panel Browser"
                            imageName:@"rectangle.stack"
                                input:@"B"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowPanelBrowserCommand:)];
    UIKeyCommand *commandPalette =
        [self yazeKeyCommandWithTitle:@"Command Palette"
                            imageName:@"command"
                                input:@"P"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowCommandPaletteCommand:)];
    UIKeyCommand *settings =
        [self yazeKeyCommandWithTitle:@"Settings"
                            imageName:@"gearshape"
                                input:@","
                        modifierFlags:UIKeyModifierCommand
                               action:@selector(handleOpenSettingsCommand:)];
    return @[
      menu, openRom, openProject, projectBrowser, oracleTools, panelBrowser,
      commandPalette, settings
    ];
  }
  return @[];
}

- (void)buildMenuWithBuilder:(id<UIMenuBuilder>)builder {
  [super buildMenuWithBuilder:builder];
  if (@available(iOS 13.0, *)) {
    UIKeyCommand *menu =
        [self yazeKeyCommandWithTitle:@"Yaze Menu"
                            imageName:@"line.3.horizontal"
                                input:@"M"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowMenuCommand:)];
    UIKeyCommand *openRom =
        [self yazeKeyCommandWithTitle:@"Open ROM"
                            imageName:@"folder"
                                input:@"O"
                        modifierFlags:UIKeyModifierCommand
                               action:@selector(handleOpenRomCommand:)];
    UIKeyCommand *openProject =
        [self yazeKeyCommandWithTitle:@"Open Project"
                            imageName:@"folder.badge.person.crop"
                                input:@"O"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleOpenProjectCommand:)];
    UICommand *projectBrowser =
        [UICommand commandWithTitle:@"Projects"
                              image:[UIImage systemImageNamed:@"folder.badge.gearshape"]
                             action:@selector(handleShowProjectBrowserCommand:)
                       propertyList:nil];
    UICommand *oracleTools =
        [UICommand commandWithTitle:@"Oracle Tools"
                              image:[UIImage systemImageNamed:@"wand.and.stars"]
                             action:@selector(handleShowOracleToolsCommand:)
                       propertyList:nil];
    UIKeyCommand *panelBrowser =
        [self yazeKeyCommandWithTitle:@"Panel Browser"
                            imageName:@"rectangle.stack"
                                input:@"B"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowPanelBrowserCommand:)];
    UIKeyCommand *commandPalette =
        [self yazeKeyCommandWithTitle:@"Command Palette"
                            imageName:@"command"
                                input:@"P"
                        modifierFlags:UIKeyModifierCommand | UIKeyModifierShift
                               action:@selector(handleShowCommandPaletteCommand:)];
    UICommand *settings =
        [UICommand commandWithTitle:@"Settings"
                              image:[UIImage systemImageNamed:@"gearshape"]
                             action:@selector(handleOpenSettingsCommand:)
                       propertyList:nil];
    UICommand *aiHosts =
        [UICommand commandWithTitle:@"AI Hosts"
                              image:[UIImage systemImageNamed:@"sparkles"]
                             action:@selector(handleOpenAiCommand:)
                       propertyList:nil];
    UICommand *remoteBuild =
        [UICommand commandWithTitle:@"Remote Build"
                              image:[UIImage systemImageNamed:@"hammer"]
                             action:@selector(handleOpenBuildCommand:)
                       propertyList:nil];
    UICommand *files =
        [UICommand commandWithTitle:@"Files"
                              image:[UIImage systemImageNamed:@"doc.on.doc"]
                             action:@selector(handleOpenFilesCommand:)
                       propertyList:nil];
    UIMenu *yazeMenu = [UIMenu menuWithTitle:@"Yaze"
                                       image:[UIImage systemImageNamed:@"line.3.horizontal"]
                                  identifier:@"org.halext.yaze.menu"
                                     options:0
                                    children:@[
                                      menu,
                                      openRom,
                                      openProject,
                                      projectBrowser,
                                      oracleTools,
                                      panelBrowser,
                                      commandPalette,
                                      settings,
                                      aiHosts,
                                      remoteBuild,
                                      files
                                    ]];

    [builder insertChildMenu:yazeMenu atStartOfMenuForIdentifier:UIMenuFile];
  }
}
#endif

- (void)drawInMTKView:(MTKView *)view {
  auto& app = yaze::Application::Instance();
  if (!host_initialized_ || !app.IsReady() || !app.GetController()->IsActive()) {
    return;
  }

  // Update ImGui display size for iOS before Tick
  // Note: Tick() calls OnInput() then OnLoad() (NewFrame) then DoRender()
  // We want to update IO before NewFrame.
  // OnInput handles SDL events.
  
  ImGuiIO &io = ImGui::GetIO();
  const CGSize bounds = view.bounds.size;
  io.DisplaySize = ImVec2(bounds.width, bounds.height);

  const float scale_x =
      bounds.width > 0.0f ? view.drawableSize.width / bounds.width : 1.0f;
  const float scale_y =
      bounds.height > 0.0f ? view.drawableSize.height / bounds.height : 1.0f;
  io.DisplayFramebufferScale = ImVec2(scale_x, scale_y);

  g_ios_host.Tick();

  // Show/hide iOS software keyboard based on ImGui text input focus.
  if (io.WantTextInput && ![self isFirstResponder]) {
    [self becomeFirstResponder];
  } else if (!io.WantTextInput && [self isFirstResponder]) {
    [self resignFirstResponder];
  }
}

- (void)releaseTabletPointer:(NSNotification *)notification {
  if (![YazeIOSBridge tabletCanvasActive] || !ImGui::GetCurrentContext()) return;
  suppressFingerTap_ = YES;
  primary_touch_ = nil;
  ImGui::GetIO().AddMouseButtonEvent(0, false);
  ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
}

- (void)interruptCanvasGesture:(NSNotification *)notification {
  [YazeIOSBridge finishTabletGesture];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  if (!CGSizeEqualToSize(canvasBounds_, self.view.bounds.size)) {
    canvasBounds_ = self.view.bounds.size;
    [self interruptCanvasGesture:nil];
  }
  if (self.overlayController) {
    self.overlayController.view.frame = self.view.bounds;
  }
}

- (void)attachSwiftUIOverlayIfNeeded {
  if (self.overlayController) {
    return;
  }
  Class overlayClass = NSClassFromString(@"YazeOverlayHostingController");
  if (!overlayClass) {
    NSLog(@"SwiftUI overlay controller not found");
    return;
  }
  UIViewController *overlay = [[overlayClass alloc] init];
  if (!overlay) {
    return;
  }
  overlay.view.backgroundColor = [UIColor clearColor];
  overlay.view.opaque = NO;
  overlay.view.frame = self.view.bounds;
  overlay.view.autoresizingMask =
      UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  [self addChildViewController:overlay];
  YazeOverlayContainer *container =
      [[YazeOverlayContainer alloc] initWithFrame:self.view.bounds];
  container.autoresizingMask = overlay.view.autoresizingMask;
  [self.view addSubview:container];
  [container addSubview:overlay.view];
  [overlay didMoveToParentViewController:self];
  self.overlayController = overlay;
}

// ----------------------------------------------------------------------------
// Open-In-Place (.yazeproj) document handling
// ----------------------------------------------------------------------------

- (NSURL *)yazeSettingsFileURL {
  NSArray<NSURL *> *urls =
      [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory
                                             inDomains:NSUserDomainMask];
  NSURL *documents = urls.firstObject;
  if (!documents) {
    return nil;
  }

  NSURL *root = [documents URLByAppendingPathComponent:@"Yaze" isDirectory:YES];
  [[NSFileManager defaultManager] createDirectoryAtURL:root
                           withIntermediateDirectories:YES
                                            attributes:nil
                                                 error:nil];
  return [root URLByAppendingPathComponent:@"settings.json"];
}

- (void)updateSettingsLastProjectPath:(NSString *)projectPath
                              romPath:(NSString *)romPath {
  NSURL *settingsURL = [self yazeSettingsFileURL];
  if (!settingsURL) {
    return;
  }

  NSFileManager *fm = [NSFileManager defaultManager];
  NSMutableDictionary *root = [NSMutableDictionary dictionary];
  if ([fm fileExistsAtPath:settingsURL.path]) {
    NSData *data = [NSData dataWithContentsOfURL:settingsURL];
    if (data.length > 0) {
      id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
      if ([obj isKindOfClass:[NSDictionary class]]) {
        root = [obj mutableCopy];
      }
    }
  }

  NSMutableDictionary *general = nil;
  id existing_general = root[@"general"];
  if ([existing_general isKindOfClass:[NSDictionary class]]) {
    general = [existing_general mutableCopy];
  } else {
    general = [NSMutableDictionary dictionary];
  }

  if (projectPath.length > 0) {
    general[@"last_project_path"] = projectPath;
  }
  if (romPath.length > 0) {
    general[@"last_rom_path"] = romPath;
  }
  root[@"general"] = general;
  if (!root[@"version"]) {
    root[@"version"] = @(1);
  }

  NSJSONWritingOptions options = 0;
  if (@available(iOS 11.0, *)) {
    options = NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys;
  } else {
    options = NSJSONWritingPrettyPrinted;
  }

  NSData *out = [NSJSONSerialization dataWithJSONObject:root options:options error:nil];
  if (!out) {
    return;
  }
  [out writeToURL:settingsURL atomically:YES];

  // Ask the live settings store (Swift) to reload, so the overlay updates
  // immediately when the app is already running.
  [[NSNotificationCenter defaultCenter]
      postNotificationName:@"yaze.settings.reload"
                    object:nil];
}

- (void)beginSecurityScopeForURL:(NSURL *)url {
  if (security_scoped_url_ && security_scope_granted_) {
    [security_scoped_url_ stopAccessingSecurityScopedResource];
  }
  security_scoped_url_ = url;
  security_scope_granted_ = NO;
  if (!url) {
    return;
  }
  security_scope_granted_ = [url startAccessingSecurityScopedResource];
}

// If the system hands us a URL inside a `.yazeproj` package (common with file
// provider/iCloud workflows), walk up to the bundle root so subsequent file
// access (rom, project snapshot) succeeds under a single security scope.
- (NSURL *)resolveYazeProjectBundleRootForURL:(NSURL *)url {
  if (!url) {
    return nil;
  }

  NSString *ext = [[url pathExtension] lowercaseString];
  if ([ext isEqualToString:@"yazeproj"]) {
    return url;
  }

  NSURL *current = url;
  for (int i = 0; i < 10; i++) {
    NSURL *parent = [current URLByDeletingLastPathComponent];
    if (!parent || [parent.path isEqualToString:current.path]) {
      break;
    }
    NSString *parent_ext = [[parent pathExtension] lowercaseString];
    if ([parent_ext isEqualToString:@"yazeproj"]) {
      return parent;
    }
    current = parent;
  }

  // Heuristic fallback: directory containing expected bundle markers.
  BOOL is_dir = NO;
  if ([[NSFileManager defaultManager] fileExistsAtPath:url.path
                                           isDirectory:&is_dir] &&
      is_dir) {
    NSURL *project_file = [url URLByAppendingPathComponent:@"project.yaze"];
    NSURL *rom_file = [url URLByAppendingPathComponent:@"rom"];
    if ([[NSFileManager defaultManager] fileExistsAtPath:project_file.path] &&
        [[NSFileManager defaultManager] fileExistsAtPath:rom_file.path]) {
      return url;
    }
  }

  return url;
}

- (void)openURLNow:(NSURL *)url {
  if (!url) {
    return;
  }

  url = [self resolveYazeProjectBundleRootForURL:url] ?: url;

  // iCloud Drive items may be lazily downloaded. Request a download if needed.
  [[NSFileManager defaultManager] startDownloadingUbiquitousItemAtURL:url error:nil];
  if ([[[url pathExtension] lowercaseString] isEqualToString:@"yazeproj"]) {
    [[NSFileManager defaultManager]
        startDownloadingUbiquitousItemAtURL:[url URLByAppendingPathComponent:@"project.yaze"]
                                     error:nil];
    [[NSFileManager defaultManager]
        startDownloadingUbiquitousItemAtURL:[url URLByAppendingPathComponent:@"rom"]
                                     error:nil];
  }

  NSString *path = url.path;
  if (!path || path.length == 0) {
    return;
  }

  // Update settings for UX (overlay status + "restore last session").
  if ([[url.pathExtension lowercaseString] isEqualToString:@"yazeproj"]) {
    NSString *romPath = [[url URLByAppendingPathComponent:@"rom"] path];
    [self updateSettingsLastProjectPath:path romPath:romPath ?: @""];
  }

  if (!self.controller || !self.controller->editor_manager()) {
    return;
  }
  std::string cpp_path([path UTF8String]);
  (void)self.controller->editor_manager()->OpenRomOrProject(cpp_path);
}

- (void)queueOpenURL:(NSURL *)url {
  if (!url) {
    return;
  }

  NSURL *resolved = [self resolveYazeProjectBundleRootForURL:url] ?: url;

  // Keep security-scoped access alive for the duration of the opened project.
  // Prefer the bundle root so child reads succeed.
  [self beginSecurityScopeForURL:resolved];
  if (!security_scope_granted_ && resolved != url) {
    // Fallback: keep access to the picked URL if root access wasn't granted.
    [self beginSecurityScopeForURL:url];
    resolved = url;
  }

  if (!host_initialized_) {
    pending_open_url_ = resolved;
    return;
  }

  // Avoid scene-update watchdog termination: return quickly from the UIKit
  // callback, then perform project loading on the next run loop tick.
  dispatch_async(dispatch_get_main_queue(), ^{
    [self openURLNow:resolved];
  });
}

- (void)mtkView:(MTKView *)view drawableSizeWillChange:(CGSize)size {
}

// ----------------------------------------------------------------------------
// Input processing
// ----------------------------------------------------------------------------

#if !TARGET_OS_OSX

// The full workspace retains direct ImGui touch. In canvas focus only
// Pencil sends a drag. UIKit resolves finger taps against pan and pinch.
- (void)UpdateIOWithTouchEvent:(UIEvent *)event {
  ImGuiIO &io = ImGui::GetIO();

  UITouch *active_touch = nil;
  const bool primary_was_stylus =
      primary_touch_ != nil && primary_touch_.type == UITouchTypeStylus;

  // Prefer Apple Pencil/stylus if present for precision input.
  for (UITouch *touch in event.allTouches) {
    if (touch.type == UITouchTypeStylus &&
        touch.phase != UITouchPhaseEnded &&
        touch.phase != UITouchPhaseCancelled) {
      active_touch = touch;
      break;
    }
  }

  if ([YazeIOSBridge tabletCanvasActive]) {
    if ([[YazeIOSBridge currentEditorType] isEqualToString:@"Palette"]) return;
    // A finger is not a mouse-down. Tap commits only after pan and pinch
    // fail. A second finger, palm or interrupted stroke never starts a mark.
    if (active_touch) {
      suppressFingerTap_ = YES;
      if (active_touch != primary_touch_ && active_touch.phase != UITouchPhaseBegan)
        return;  // Do not resume a cancelled stroke after a resize.
    } else if (!primary_was_stylus) {
      if (event.allTouches.count != 1) suppressFingerTap_ = YES;
      return;
    }
  }

  // If no stylus, keep the primary touch if it's still active.
  if (!active_touch && primary_touch_ &&
      [event.allTouches containsObject:primary_touch_]) {
    if (primary_touch_.phase != UITouchPhaseEnded &&
        primary_touch_.phase != UITouchPhaseCancelled) {
      active_touch = primary_touch_;
    }
  }

  // If we were interacting with the stylus and it just lifted, do NOT adopt a
  // different in-flight touch (e.g. palm/finger resting on the screen). This
  // prevents ImGui drags (like moving windows) from snapping back when the
  // stylus ends.
  if (!active_touch && primary_was_stylus) {
    primary_touch_ = nil;
    io.AddMouseSourceEvent(ImGuiMouseSource_Pen);
    io.AddMouseButtonEvent(0, false);
    return;
  }

  // Otherwise, fall back to a new direct touch (only on Began).
  if (!active_touch) {
    for (UITouch *touch in event.allTouches) {
      if (touch.type == UITouchTypeDirect &&
          touch.phase == UITouchPhaseBegan) {
        active_touch = touch;
        break;
      }
    }
  }

  if (!active_touch) {
    for (UITouch *touch in event.allTouches) {
      if (touch.phase == UITouchPhaseBegan) {
        active_touch = touch;
        break;
      }
    }
  }

  if (active_touch) {
    UITouch *sample_touch = active_touch;
    if (@available(iOS 9.0, *)) {
      NSArray<UITouch *> *coalesced =
          [event coalescedTouchesForTouch:active_touch];
      if (coalesced.count > 0) {
        sample_touch = coalesced.lastObject;
      }
    }

    primary_touch_ = active_touch;
    ImGuiMouseSource source = ImGuiMouseSource_TouchScreen;
    if (active_touch.type == UITouchTypeStylus) {
      source = ImGuiMouseSource_Pen;
    }
    io.AddMouseSourceEvent(source);

    CGPoint touchLocation = CGPointZero;
    if (@available(iOS 9.0, *)) {
      if (active_touch.type == UITouchTypeStylus) {
        touchLocation = [sample_touch preciseLocationInView:self.view];
      } else {
        touchLocation = [sample_touch locationInView:self.view];
      }
    } else {
      touchLocation = [sample_touch locationInView:self.view];
    }

    io.AddMousePosEvent(touchLocation.x, touchLocation.y);
    bool is_down = active_touch.phase != UITouchPhaseEnded &&
                   active_touch.phase != UITouchPhaseCancelled;
    io.AddMouseButtonEvent(0, is_down);
  } else {
    primary_touch_ = nil;
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    io.AddMouseButtonEvent(0, false);
  }
}

- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  [self UpdateIOWithTouchEvent:event];
}
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  [self UpdateIOWithTouchEvent:event];
}
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  [self UpdateIOWithTouchEvent:event];
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event {
  [self UpdateIOWithTouchEvent:event];
}

- (void)HoverGesture:(UIHoverGestureRecognizer *)gesture {
  ImGuiIO &io = ImGui::GetIO();
  io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
  // Cast to UIGestureRecognizer to UIGestureRecognizer to get locationInView
  UIGestureRecognizer *gestureRecognizer = (UIGestureRecognizer *)gesture;
  if (gesture.zOffset < 0.50 && !primary_touch_) {
    io.AddMousePosEvent([gestureRecognizer locationInView:self.view].x,
                        [gestureRecognizer locationInView:self.view].y);
  }
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)recognizer
       shouldReceiveTouch:(UITouch *)touch {
  if (![YazeIOSBridge tabletCanvasActive])
    return recognizer != canvasPan_ && recognizer != canvasTap_;
  if ([touch.view isDescendantOfView:self.overlayController.view] ||
      primary_touch_.type == UITouchTypeStylus || recognizer == _longPressRecognizer ||
      [recognizer isKindOfClass:[UISwipeGestureRecognizer class]] ||
      [recognizer isKindOfClass:[UIScreenEdgePanGestureRecognizer class]]) return NO;
  if (recognizer == canvasTap_) {
    if (![YazeIOSBridge fingerTapEditing]) return NO;
    suppressFingerTap_ = NO;
  }
  return YES;
}

- (void)handleCanvasTap:(UITapGestureRecognizer *)gesture {
  if (![YazeIOSBridge tabletCanvasActive] || ![YazeIOSBridge fingerTapEditing] ||
      suppressFingerTap_ || primary_touch_) return;
  CGPoint location = [gesture locationInView:self.view];
  auto& io = ImGui::GetIO();
  io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
  io.AddMousePosEvent(location.x, location.y);
  io.AddMouseButtonEvent(0, true);
  io.AddMouseButtonEvent(0, false);
}

- (void)HandlePinch:(UIPinchGestureRecognizer *)gesture {
  if ([YazeIOSBridge tabletCanvasActive]) {
    suppressFingerTap_ = YES;
    if (primary_touch_) {
      ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
      return;
    }
  }
  ImGuiIO &io = ImGui::GetIO();
  io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);

  // Update cursor position to pinch midpoint for zoom-toward-center behavior
  CGPoint location = [gesture locationInView:self.view];
  io.AddMousePosEvent(location.x, location.y);

  if (gesture.state == UIGestureRecognizerStateBegan) {
    previous_pinch_scale_ = gesture.scale;
    pinch_velocity_ = 0.0f;
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
  } else if (gesture.state == UIGestureRecognizerStateChanged) {
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    float raw_delta = gesture.scale - previous_pinch_scale_;

    // Exponential moving average for smoother zoom
    constexpr float kSmoothingFactor = 0.3f;
    pinch_velocity_ = pinch_velocity_ * (1.0f - kSmoothingFactor) +
                      raw_delta * kSmoothingFactor;

    io.AddMouseWheelEvent(0.0f, pinch_velocity_);
    previous_pinch_scale_ = gesture.scale;
  } else if (gesture.state == UIGestureRecognizerStateEnded ||
             gesture.state == UIGestureRecognizerStateCancelled) {
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    previous_pinch_scale_ = 1.0f;
    pinch_velocity_ = 0.0f;
  }
}

- (void)HandleTwoFingerPan:(UIPanGestureRecognizer *)gesture {
  if (gesture == canvasPan_ && ![YazeIOSBridge tabletCanvasActive]) return;
  if ([YazeIOSBridge tabletCanvasActive]) {
    suppressFingerTap_ = YES;
    if (primary_touch_ || _pinchRecognizer.state == UIGestureRecognizerStateBegan ||
        _pinchRecognizer.state == UIGestureRecognizerStateChanged) {
      [gesture setTranslation:CGPointZero inView:self.view];
      return;
    }
  }
  ImGuiIO &io = ImGui::GetIO();
  io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);

  if ([YazeIOSBridge tabletCanvasActive]) {
    CGPoint point = [gesture locationInView:self.view];
    io.AddMousePosEvent(point.x, point.y);
  }
  CGPoint translation = [gesture translationInView:self.view];
  // Send as mouse wheel events so Canvas pan responds
  // Scale down to get reasonable scroll speed
  float dx = static_cast<float>(translation.x) * 0.05f;
  float dy = static_cast<float>(translation.y) * 0.05f;
  io.AddMouseWheelEvent(dx, dy);

  // Reset translation so we get deltas each callback
  [gesture setTranslation:CGPointZero inView:self.view];

  CGPoint location = [gesture locationInView:self.view];
  io.AddMousePosEvent(location.x, location.y);
}

- (void)handleLongPress:(UILongPressGestureRecognizer *)gesture {
  ImGuiIO &io = ImGui::GetIO();
  io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
  io.AddMouseButtonEvent(1, gesture.state == UIGestureRecognizerStateBegan);
  UIGestureRecognizer *gestureRecognizer = (UIGestureRecognizer *)gesture;
  io.AddMousePosEvent([gestureRecognizer locationInView:self.view].x,
                      [gestureRecognizer locationInView:self.view].y);
  if (gesture.state == UIGestureRecognizerStateBegan) {
    yaze::platform::ios::TriggerHaptic(yaze::platform::ios::HapticStyle::kMedium);
  }
}

- (void)handleThreeFingerSwipeLeft:(UISwipeGestureRecognizer *)gesture {
  // Three-finger swipe left = Undo (iOS convention)
  // Inject Ctrl+Z — the shortcut system treats Ctrl/Super as equivalent on macOS.
  ImGuiIO &io = ImGui::GetIO();
  io.AddKeyEvent(ImGuiMod_Ctrl, true);
  io.AddKeyEvent(ImGuiKey_Z, true);
  io.AddKeyEvent(ImGuiKey_Z, false);
  io.AddKeyEvent(ImGuiMod_Ctrl, false);
  yaze::platform::ios::TriggerHaptic(yaze::platform::ios::HapticStyle::kLight);
}

- (void)handleThreeFingerSwipeRight:(UISwipeGestureRecognizer *)gesture {
  // Three-finger swipe right = Redo (iOS convention)
  // Inject Ctrl+Shift+Z — mapped to redo in the shortcut configurator.
  ImGuiIO &io = ImGui::GetIO();
  io.AddKeyEvent(ImGuiMod_Ctrl, true);
  io.AddKeyEvent(ImGuiMod_Shift, true);
  io.AddKeyEvent(ImGuiKey_Z, true);
  io.AddKeyEvent(ImGuiKey_Z, false);
  io.AddKeyEvent(ImGuiMod_Shift, false);
  io.AddKeyEvent(ImGuiMod_Ctrl, false);
  yaze::platform::ios::TriggerHaptic(yaze::platform::ios::HapticStyle::kLight);
}

- (void)handleEdgeSwipe:(UIScreenEdgePanGestureRecognizer *)gesture {
  if (gesture.state == UIGestureRecognizerStateBegan) {
    // Inject Ctrl+B — the shortcut for view.toggle_activity_bar.
    ImGuiIO &io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_B, true);
    io.AddKeyEvent(ImGuiKey_B, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    yaze::platform::ios::TriggerHaptic(yaze::platform::ios::HapticStyle::kMedium);
  }
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)gestureRecognizer
    shouldRecognizeSimultaneouslyWithGestureRecognizer:
        (UIGestureRecognizer *)otherGestureRecognizer {
  (void)gestureRecognizer;
  (void)otherGestureRecognizer;
  return YES;
}

#endif

@end

// ----------------------------------------------------------------------------
// YazeUnifiedRootViewController + SceneDelegate (UIScene lifecycle)
// ----------------------------------------------------------------------------

#if !TARGET_OS_OSX

@interface YazeUnifiedRootViewController : UIViewController
@property(nonatomic, strong, nullable) UIViewController *companionController;
@property(nonatomic, strong, nullable) AppViewController *imguiController;
@property(nonatomic, assign) BOOL showingImGui;
- (void)showCompanionWorkspace;
- (void)showImGuiWorkspaceWithEditor:(nullable NSString *)editorName
                              roomID:(NSInteger)roomID;
- (void)handleIncomingURL:(NSURL *)url;
@end

@implementation YazeUnifiedRootViewController {
  id modeObserver_;
}

- (void)dealloc {
  if (modeObserver_) {
    [[NSNotificationCenter defaultCenter] removeObserver:modeObserver_];
    modeObserver_ = nil;
  }
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor systemBackgroundColor];

  __weak YazeUnifiedRootViewController *weakSelf = self;
  modeObserver_ = [[NSNotificationCenter defaultCenter]
      addObserverForName:@"yaze.workspace.switchMode"
                  object:nil
                   queue:[NSOperationQueue mainQueue]
              usingBlock:^(NSNotification *note) {
                __strong YazeUnifiedRootViewController *strongSelf = weakSelf;
                if (!strongSelf) {
                  return;
                }
                NSString *mode = note.userInfo[@"mode"];
                if ([mode isEqualToString:@"imgui"]) {
                  NSString *editor = note.userInfo[@"editor"];
                  NSNumber *roomNum = note.userInfo[@"roomID"];
                  NSInteger roomID = roomNum ? [roomNum integerValue] : -1;
                  [strongSelf showImGuiWorkspaceWithEditor:editor roomID:roomID];
                } else if ([mode isEqualToString:@"companion"]) {
                  [strongSelf showCompanionWorkspace];
                }
              }];

  // iPad opens directly into the full ImGui canvas (with a 1-tap Hub switcher),
  // while iPhone launches into the SwiftUI Workspace (with a 1-tap ImGui switcher).
  if (UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad) {
    [self showImGuiWorkspaceWithEditor:nil roomID:-1];
  } else {
    [self showCompanionWorkspace];
  }
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  if (self.companionController) {
    self.companionController.view.frame = self.view.bounds;
  }
  if (self.imguiController) {
    self.imguiController.view.frame = self.view.bounds;
  }
}

- (void)ensureCompanionController {
  if (self.companionController) {
    return;
  }
  Class companionClass = NSClassFromString(@"YazeCompanionHostingController");
  if (!companionClass) {
    return;
  }
  UIViewController *vc = [[companionClass alloc] init];
  if (!vc) {
    return;
  }
  vc.view.frame = self.view.bounds;
  vc.view.autoresizingMask =
      UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  [self addChildViewController:vc];
  [self.view addSubview:vc.view];
  [vc didMoveToParentViewController:self];
  self.companionController = vc;
}

- (void)ensureImGuiController {
  if (self.imguiController) {
    return;
  }
  AppViewController *vc = [[AppViewController alloc] init];
  vc.view.frame = self.view.bounds;
  vc.view.autoresizingMask =
      UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  [self addChildViewController:vc];
  [self.view addSubview:vc.view];
  [vc didMoveToParentViewController:self];
  self.imguiController = vc;
}

- (void)showCompanionWorkspace {
  [self ensureCompanionController];
  if (self.imguiController) {
    self.imguiController.mtkView.paused = YES;
    if ([self.imguiController isFirstResponder]) {
      [self.imguiController resignFirstResponder];
    }
    self.imguiController.view.hidden = YES;
  }
  if (self.companionController) {
    self.companionController.view.frame = self.view.bounds;
    self.companionController.view.hidden = NO;
    [self.view bringSubviewToFront:self.companionController.view];
  }
  self.showingImGui = NO;
}

- (void)showImGuiWorkspaceWithEditor:(nullable NSString *)editorName
                              roomID:(NSInteger)roomID {
  [self ensureImGuiController];
  if (self.companionController) {
    self.companionController.view.hidden = YES;
  }
  if (self.imguiController) {
    self.imguiController.view.frame = self.view.bounds;
    self.imguiController.view.hidden = NO;
    [self.view bringSubviewToFront:self.imguiController.view];
    self.imguiController.mtkView.paused = NO;
  }
  self.showingImGui = YES;

  NSString *copiedEditor = [editorName copy];
  if (copiedEditor.length > 0 || roomID >= 0) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (copiedEditor.length > 0) {
        [YazeIOSBridge switchToEditor:copiedEditor];
      }
      if (roomID >= 0) {
        [YazeIOSBridge focusDungeonRoom:roomID];
      }
    });
  }
}

- (void)handleIncomingURL:(NSURL *)url {
  if (!url) {
    return;
  }
  if ([[url.scheme lowercaseString] isEqualToString:@"yaze"]) {
    [self ensureCompanionController];
    [[NSNotificationCenter defaultCenter]
        postNotificationName:@"yaze.pairing.openURL"
                      object:nil
                    userInfo:@{@"url" : url}];
    return;
  }
  [self showImGuiWorkspaceWithEditor:nil roomID:-1];
  [self.imguiController queueOpenURL:url];
}

@end

@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation SceneDelegate

- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)connectionOptions {
  if (![scene isKindOfClass:[UIWindowScene class]]) {
    return;
  }
  UIWindowScene *windowScene = (UIWindowScene *)scene;
  YazeUnifiedRootViewController *rootViewController =
      [[YazeUnifiedRootViewController alloc] init];
  self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
  self.window.rootViewController = rootViewController;
  [self.window makeKeyAndVisible];

  if (@available(iOS 13.0, *)) {
    for (UIOpenURLContext *context in connectionOptions.URLContexts) {
      if (context.URL) {
        [rootViewController handleIncomingURL:context.URL];
        break;
      }
    }
  }
}

- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)URLContexts {
  (void)scene;
  UIViewController *rootVC = self.window.rootViewController;
  if ([rootVC isKindOfClass:[YazeUnifiedRootViewController class]]) {
    YazeUnifiedRootViewController *unified = (YazeUnifiedRootViewController *)rootVC;
    for (UIOpenURLContext *context in URLContexts) {
      if (context.URL) {
        [unified handleIncomingURL:context.URL];
        break;
      }
    }
    return;
  }
  if ([rootVC isKindOfClass:[AppViewController class]]) {
    AppViewController *appRoot = (AppViewController *)rootVC;
    for (UIOpenURLContext *context in URLContexts) {
      if (context.URL) {
        [appRoot queueOpenURL:context.URL];
        break;
      }
    }
  }
}

@end

#endif

// ----------------------------------------------------------------------------
// AppDelegate
// ----------------------------------------------------------------------------

#if TARGET_OS_OSX

@interface AppDelegate : NSObject <NSApplicationDelegate>
@property(nonatomic, strong) NSWindow *window;
@end

@implementation AppDelegate

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
  return YES;
}

- (instancetype)init {
  if (self = [super init]) {
    NSViewController *rootViewController = [[AppViewController alloc] initWithNibName:nil
                                                                               bundle:nil];
    self.window = [[NSWindow alloc]
        initWithContentRect:NSZeroRect
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    self.window.contentViewController = rootViewController;
    [self.window center];
    [self.window makeKeyAndOrderFront:self];
  }
  return self;
}

@end

#else

@interface AppDelegate : UIResponder <UIApplicationDelegate, UIDocumentPickerDelegate>
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, copy) void (^completionHandler)(NSString *selectedFile);
@property(nonatomic, strong) UIDocumentPickerViewController *documentPicker;
@end

@implementation AppDelegate

- (BOOL)application:(UIApplication *)application
    didFinishLaunchingWithOptions:(NSDictionary<UIApplicationLaunchOptionsKey, id> *)launchOptions {
  if (@available(iOS 13.0, *)) {
    return YES;
  }
  UIViewController *rootViewController = [[AppViewController alloc] init];
  self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
  self.window.rootViewController = rootViewController;
  [self.window makeKeyAndVisible];
  return YES;
}

- (UISceneConfiguration *)application:(UIApplication *)application
    configurationForConnectingSceneSession:(UISceneSession *)connectingSceneSession
                                   options:(UISceneConnectionOptions *)options {
  if (@available(iOS 13.0, *)) {
    UISceneConfiguration *configuration =
        [[UISceneConfiguration alloc] initWithName:@"Default Configuration"
                                       sessionRole:connectingSceneSession.role];
    configuration.delegateClass = [SceneDelegate class];
    configuration.sceneClass = [UIWindowScene class];
    return configuration;
  }
  return nil;
}

- (BOOL)application:(UIApplication *)application
            openURL:(NSURL *)url
            options:(NSDictionary<UIApplicationOpenURLOptionsKey, id> *)options {
  (void)application;
  (void)options;

  if (!url) {
    return NO;
  }

  UIViewController *rootViewController = self.window.rootViewController;
  if ([rootViewController isKindOfClass:[YazeUnifiedRootViewController class]]) {
    [(YazeUnifiedRootViewController *)rootViewController handleIncomingURL:url];
    return YES;
  }
  if ([rootViewController isKindOfClass:[AppViewController class]]) {
    [(AppViewController *)rootViewController queueOpenURL:url];
    return YES;
  }
  return NO;
}

- (void)applicationWillTerminate:(UIApplication *)application {
  g_ios_host.Shutdown();
}

- (UIViewController *)RootViewControllerForPresenting {
  UIViewController *root = nil;
  if (@available(iOS 13.0, *)) {
    for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
      if (scene.activationState != UISceneActivationStateForegroundActive) {
        continue;
      }
      if (![scene isKindOfClass:[UIWindowScene class]]) {
        continue;
      }
      UIWindowScene *windowScene = (UIWindowScene *)scene;
      for (UIWindow *window in windowScene.windows) {
        if (window.isKeyWindow && window.rootViewController) {
          root = window.rootViewController;
          break;
        }
      }
      if (!root && windowScene.windows.count > 0 &&
          windowScene.windows.firstObject.rootViewController) {
        root = windowScene.windows.firstObject.rootViewController;
      }
      if (root) {
        break;
      }
    }
  }

  if (!root) {
    root = self.window.rootViewController;
  }
  while (root.presentedViewController && !root.presentedViewController.isBeingDismissed) {
    root = root.presentedViewController;
  }
  return root;
}

- (void)PresentDocumentPickerWithCompletionHandler:
    (void (^)(NSString *selectedFile))completionHandler
                                   allowedTypes:(NSArray<UTType*> *)allowedTypes {
  self.completionHandler = completionHandler;

  NSArray<UTType*>* documentTypes = allowedTypes;
  if (!documentTypes || documentTypes.count == 0) {
    documentTypes = @[ UTTypeData ];
  }
  UIViewController *rootViewController = [self RootViewControllerForPresenting];
  if (!rootViewController) {
    if (self.completionHandler) {
      self.completionHandler(@"");
    }
    self.completionHandler = nil;
    return;
  }
  _documentPicker =
      [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:documentTypes];
  _documentPicker.delegate = self;
  _documentPicker.modalPresentationStyle = UIModalPresentationFormSheet;

  [rootViewController presentViewController:_documentPicker animated:YES completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController *)controller
    didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
  NSURL *selectedFileURL = [urls firstObject];

  if (self.completionHandler) {
    if (selectedFileURL) {
      // Copy the ROM to a persistent sandbox directory so the path remains
      // valid across app sessions. NSTemporaryDirectory() is cleared by the
      // system, which would cause project files to save a stale temp path.
      NSArray<NSURL *> *docURLs = [[NSFileManager defaultManager]
          URLsForDirectory:NSDocumentDirectory
                 inDomains:NSUserDomainMask];
      NSURL *docsURL = docURLs.firstObject;
      NSURL *romsDir = [[docsURL URLByAppendingPathComponent:@"Yaze"
                                                 isDirectory:YES]
          URLByAppendingPathComponent:@"ROMs"
                          isDirectory:YES];
      [[NSFileManager defaultManager] createDirectoryAtURL:romsDir
                               withIntermediateDirectories:YES
                                                attributes:nil
                                                     error:nil];

      NSString *fileName = [selectedFileURL lastPathComponent];
      NSURL *destURL = [romsDir URLByAppendingPathComponent:fileName];

      // Trigger iCloud download before copying (safe no-op for local files).
      [selectedFileURL startAccessingSecurityScopedResource];
      [[NSFileManager defaultManager]
          startDownloadingUbiquitousItemAtURL:selectedFileURL
                                        error:nil];

      NSError *error = nil;
      // If the file already exists in the sandbox, skip the copy.
      if ([[NSFileManager defaultManager] fileExistsAtPath:destURL.path]) {
        [selectedFileURL stopAccessingSecurityScopedResource];
        self.completionHandler(destURL.path);
      } else {
        BOOL success = [[NSFileManager defaultManager]
            copyItemAtURL:selectedFileURL
                    toURL:destURL
                    error:&error];
        [selectedFileURL stopAccessingSecurityScopedResource];

        if (success) {
          NSLog(@"ROM copied to persistent path: %@", destURL.path);
          self.completionHandler(destURL.path);
        } else {
          NSLog(@"Failed to copy ROM to Documents/Yaze/ROMs/: %@", error);
          self.completionHandler(@"");
        }
      }
    } else {
      self.completionHandler(@"");
    }
  }
  self.completionHandler = nil;
  [controller dismissViewControllerAnimated:YES completion:nil];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
  if (self.completionHandler) {
    self.completionHandler(@"");
  }
  self.completionHandler = nil;
  [controller dismissViewControllerAnimated:YES completion:nil];
}

@end

#endif

// ----------------------------------------------------------------------------
// Application main() function
// ----------------------------------------------------------------------------

#if TARGET_OS_OSX
int main(int argc, const char *argv[]) { return NSApplicationMain(argc, argv); }
#else

int main(int argc, char *argv[]) {
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([AppDelegate class]));
  }
}

#endif
