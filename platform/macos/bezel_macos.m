/* SPDX-License-Identifier: Apache-2.0
 *
 * bezel_macos.m - Bezel platform layer for macOS (AppKit + WKWebView).
 *
 * Build:  clang -O2 -fobjc-arc -Iplatform -c platform/macos/bezel_macos.m
 * Link:   -framework Cocoa -framework WebKit -framework JavaScriptCore
 *         -framework UniformTypeIdentifiers
 * Needs macOS 11.0 or later.
 *
 * Launch order: the window goes up first, already in the page's background
 * colour, and the page is loaded behind it. bezel__page_background decides
 * whether that colour is known. If it is not, the window waits for the page,
 * for one second at most.
 */
#import <Cocoa/Cocoa.h>
#import <JavaScriptCore/JavaScriptCore.h>
#import <QuartzCore/CATransaction.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>

#define BEZEL_PLATFORM_IMPLEMENTATION
#include "bezel_platform.h"

#if !__has_feature(objc_arc)
#error "bezel_macos.m must be compiled with -fobjc-arc"
#endif

static NSString *BZStr(const char *s)
{
    return s ? [NSString stringWithUTF8String:s] : nil;
}

static char *BZDup(NSString *s)
{
    const char *utf8 = s.UTF8String;
    size_t n;
    char *copy;
    if (!utf8) return NULL;
    n = strlen(utf8) + 1;
    copy = bezel_alloc(n);
    if (copy) memcpy(copy, utf8, n);
    return copy;
}

static void BZOnMain(dispatch_block_t block)
{
    if ([NSThread isMainThread]) block();
    else dispatch_async(dispatch_get_main_queue(), block);
}

static void BZOnMainSync(dispatch_block_t block)
{
    if ([NSThread isMainThread]) block();
    else dispatch_sync(dispatch_get_main_queue(), block);
}

/* ------------------------------------------------------------------------ */

@interface BezelApp : NSObject <NSApplicationDelegate, NSWindowDelegate,
                                WKNavigationDelegate, WKUIDelegate,
                                WKScriptMessageHandler, WKURLSchemeHandler>
@property(nonatomic, readonly) int exitCode;
@property(nonatomic, readonly) BOOL headless;
@property(nonatomic, readonly) BOOL started;
@property(nonatomic, readonly) NSString *appName;
@property(nonatomic, readonly) NSWindow *window;
@property(nonatomic, readonly) WKWebView *webView;
- (instancetype)initWithConfig:(const BezelWindowConfig *)cfg
                         entry:(NSURL *)entry
                          eval:(NSString *)eval
                    screenshot:(NSString *)screenshot
                    autoExitMs:(int)autoExitMs;
- (void)start;
- (void)teardown;
- (void)stopWithCode:(int)code;
- (void)showMainWindow:(id)sender;
- (void)snapshotToPath:(NSString *)path completion:(void (^)(BOOL ok))done;
@end

static BezelApp *gApp;
static NSStatusItem *gStatusItem;
static BOOL gTrayPending;
static NSString *gTrayTitle, *gTrayTip;

static void BZApplyTray(NSString *title, NSString *tip)
{
    if (!gApp.started) { /* remember it until the app is up */
        gTrayPending = YES;
        gTrayTitle = title;
        gTrayTip = tip;
        return;
    }
    gTrayPending = NO;
    if (gApp.headless) return;
    if (!title && !tip) {
        if (gStatusItem) {
            [[NSStatusBar systemStatusBar] removeStatusItem:gStatusItem];
            gStatusItem = nil;
        }
        return;
    }
    if (!gStatusItem) {
        NSMenu *menu = [NSMenu new];
        NSMenuItem *show = [menu addItemWithTitle:@"Show Window"
                                           action:@selector(showMainWindow:)
                                    keyEquivalent:@""];
        show.target = gApp;
        [menu addItem:[NSMenuItem separatorItem]];
        [menu addItemWithTitle:@"Quit"
                        action:@selector(terminate:)
                 keyEquivalent:@""];
        gStatusItem = [[NSStatusBar systemStatusBar]
            statusItemWithLength:NSVariableStatusItemLength];
        gStatusItem.menu = menu;
    }
    gStatusItem.button.title = title.length ? title : gApp.appName;
    gStatusItem.button.toolTip = tip;
}

@implementation BezelApp {
    BezelWindowConfig _cfg;
    NSURL *_entry;
    NSString *_evalJS;
    NSString *_shotPath;
    int _autoExitMs;
    BOOL _hasTasks;     /* an eval and/or screenshot was requested */
    BOOL _tasksPending; /* ...and has not finished yet */
    BOOL _loaded;       /* first main-frame load has settled */
    BOOL _failed;
    BOOL _revealed; /* the window has been shown */
    BOOL _backdrop; /* the window has the page's colour until it paints */
    BOOL _stopping;
}

- (instancetype)initWithConfig:(const BezelWindowConfig *)cfg
                         entry:(NSURL *)entry
                          eval:(NSString *)eval
                    screenshot:(NSString *)screenshot
                    autoExitMs:(int)autoExitMs
{
    if ((self = [super init])) {
        _cfg = *cfg;
        _cfg.title = NULL; /* the caller's string is not ours to keep */
        _appName = BZStr(cfg->title);
        if (!_appName.length) _appName = NSProcessInfo.processInfo.processName;
        _headless = cfg->headless != 0;
        _entry = entry;
        _evalJS = eval;
        _shotPath = screenshot;
        _autoExitMs = autoExitMs;
        _hasTasks = eval != nil || screenshot != nil;
        _tasksPending = _hasTasks;
    }
    return self;
}

/* ---- startup and shutdown ---------------------------------------------- */

- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    /* An early window asked for the focus before the launch had finished. */
    if (_revealed && !NSApp.active) [self showMainWindow:nil];
}

- (void)start
{
    if (_started) return;
    _started = YES;
    [self buildWindow];
    [self buildWebView];
    [_webView loadRequest:[NSURLRequest requestWithURL:_entry]];
    if (!_headless) [self buildMenu];
    if (gTrayPending) BZApplyTray(gTrayTitle, gTrayTip);

    __weak BezelApp *weak = self;
    if (_autoExitMs > 0) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                                     (int64_t)_autoExitMs * NSEC_PER_MSEC),
                       dispatch_get_main_queue(), ^{ [weak deadline]; });
    }
    if (!_headless) { /* never leave the user without a window */
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                       dispatch_get_main_queue(), ^{ [weak revealWindow]; });
    }
}

- (void)deadline
{
    if (_tasksPending)
        fprintf(stderr, "bezel: auto-exit after %d ms with the eval or "
                        "screenshot still pending\n", _autoExitMs);
    [self stopWithCode:_tasksPending ? BEZEL_EXIT_TIMEOUT
                       : _failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK];
}

- (void)stopWithCode:(int)code
{
    if (_stopping) return;
    _stopping = YES;
    _exitCode = code;
    [NSApp stop:nil];
    /* -stop: only takes effect after an event has been handled. */
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:0
                                         context:nil
                                         subtype:0
                                           data1:0
                                           data2:0]
             atStart:YES];
}

- (void)teardown
{
    [_webView.configuration.userContentController
        removeScriptMessageHandlerForName:@"bezel"];
    [_webView stopLoading];
    _webView.navigationDelegate = nil;
    _webView.UIDelegate = nil;
    _window.delegate = nil;
    [_window orderOut:nil];
    [_window close];
    if (gStatusItem) {
        [[NSStatusBar systemStatusBar] removeStatusItem:gStatusItem];
        gStatusItem = nil;
    }
    _webView = nil;
    _window = nil;
}

/* Cmd+Q and the Dock's Quit end bezel_run instead of calling exit(), so the
 * host program gets to clean up. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app
{
    [self stopWithCode:BEZEL_EXIT_OK];
    return NSTerminateCancel;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app
{
    return NO; /* windowWillClose: handles it */
}

- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app
{
    return YES;
}

- (void)windowWillClose:(NSNotification *)note
{
    [self stopWithCode:BEZEL_EXIT_OK];
}

- (void)showMainWindow:(id)sender
{
    if (_headless) return;
    _revealed = YES;
    [_window makeKeyAndOrderFront:nil];
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
    }
}

- (void)revealWindow
{
    if (!_revealed && !_stopping) [self showMainWindow:nil];
}

/* Shows the window before there is a web view, if it can look right. */
- (void)showEarly
{
    unsigned char rgb[3];
    if (_cfg.vibrancy) {
        /* The blur is the background. */
    } else if (_cfg.transparent) {
        return; /* nothing to show without the page */
    } else {
        BOOL dark = [[NSApp.effectiveAppearance
            bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua,
                                                 NSAppearanceNameDarkAqua ]]
            isEqualToString:NSAppearanceNameDarkAqua];
        if (!bezel__page_background(_entry.absoluteString.UTF8String, dark, rgb))
            return;
        _window.backgroundColor =
            [NSColor colorWithSRGBRed:rgb[0] / 255.0
                                green:rgb[1] / 255.0
                                 blue:rgb[2] / 255.0
                                alpha:1];
        _backdrop = YES;
    }
    [self showMainWindow:nil];
    /* The app is not active yet, so ask for the front explicitly. */
    [_window orderFrontRegardless];
    /* Without this the window server hears of the window only when the run
     * loop starts, after the web view has been built. QuartzCore is loaded by
     * AppKit; looking the class up keeps it off everyone's link line. */
    [(Class)NSClassFromString(@"CATransaction") flush];
}

#ifdef BEZEL_UPDATE_NOTICE
int bezel_update_setting(void); /* platform/bezel_update.h */
void bezel_update_set(int on);
#endif

/* ---- menu -------------------------------------------------------------- */

static NSMenuItem *BZItem(NSMenu *menu, NSString *title, SEL action,
                          NSString *key)
{
    return [menu addItemWithTitle:title action:action keyEquivalent:key];
}

- (void)buildMenu
{
    NSMenu *bar = [NSMenu new];
    NSMenu *app = [[NSMenu alloc] initWithTitle:_appName];
    NSMenu *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
    NSMenu *win = [[NSMenu alloc] initWithTitle:@"Window"];
    NSMenuItem *item;

    BZItem(app, [@"About " stringByAppendingString:_appName],
           @selector(orderFrontStandardAboutPanel:), @"");
#ifdef BEZEL_UPDATE_NOTICE
    /* The setting of the update notice; it starts to count at the next launch. */
    int updates = bezel_update_setting();
    if (updates >= 0) {
        item = BZItem(app, @"Check for Updates Automatically",
                      @selector(toggleUpdateCheck:), @"");
        item.target = self;
        item.state = updates ? NSControlStateValueOn : NSControlStateValueOff;
    }
#endif
    [app addItem:[NSMenuItem separatorItem]];
    BZItem(app, [@"Hide " stringByAppendingString:_appName],
           @selector(hide:), @"h");
    item = BZItem(app, @"Hide Others", @selector(hideOtherApplications:), @"h");
    item.keyEquivalentModifierMask =
        NSEventModifierFlagCommand | NSEventModifierFlagOption;
    BZItem(app, @"Show All", @selector(unhideAllApplications:), @"");
    [app addItem:[NSMenuItem separatorItem]];
    BZItem(app, [@"Quit " stringByAppendingString:_appName],
           @selector(terminate:), @"q");

    /* Sent down the responder chain; WKWebView implements all of these. */
    BZItem(edit, @"Undo", NSSelectorFromString(@"undo:"), @"z");
    BZItem(edit, @"Redo", NSSelectorFromString(@"redo:"), @"Z");
    [edit addItem:[NSMenuItem separatorItem]];
    BZItem(edit, @"Cut", @selector(cut:), @"x");
    BZItem(edit, @"Copy", @selector(copy:), @"c");
    BZItem(edit, @"Paste", @selector(paste:), @"v");
    BZItem(edit, @"Select All", @selector(selectAll:), @"a");

    BZItem(win, @"Minimize", @selector(performMiniaturize:), @"m");
    BZItem(win, @"Zoom", @selector(performZoom:), @"");
    BZItem(win, @"Close", @selector(performClose:), @"w");

    [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""].submenu = app;
    [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""].submenu = edit;
    if (_cfg.devtools) {
        NSMenu *view = [[NSMenu alloc] initWithTitle:@"View"];
        BZItem(view, @"Reload", @selector(reloadPage:), @"r").target = self;
        [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""].submenu = view;
    }
    [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""].submenu = win;
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = win;
}

#ifdef BEZEL_UPDATE_NOTICE
- (void)toggleUpdateCheck:(NSMenuItem *)sender
{
    bezel_update_set(!bezel_update_setting());
    sender.state = bezel_update_setting() ? NSControlStateValueOn
                                          : NSControlStateValueOff;
}

#endif
- (void)reloadPage:(id)sender
{
    [_webView reload];
}

/* ---- window and web view ----------------------------------------------- */

- (void)buildWindow
{
    CGFloat w = _cfg.width > 0 ? _cfg.width : 1024;
    CGFloat h = _cfg.height > 0 ? _cfg.height : 720;
    NSRect rect = NSMakeRect(0, 0, w, h);
    BOOL vibrancy = _cfg.vibrancy && !_headless;
    BOOL frameless = _cfg.frameless && !_headless;
    NSWindowStyleMask mask = NSWindowStyleMaskBorderless;

    if (!_headless) {
        mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
               NSWindowStyleMaskMiniaturizable;
        if (_cfg.resizable) mask |= NSWindowStyleMaskResizable;
        if (frameless || vibrancy) mask |= NSWindowStyleMaskFullSizeContentView;
    }
    _window = [[NSWindow alloc] initWithContentRect:rect
                                          styleMask:mask
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.title = _appName;
    _window.delegate = self;
    if (_cfg.min_w > 0 || _cfg.min_h > 0)
        _window.contentMinSize = NSMakeSize(MAX(_cfg.min_w, 1),
                                            MAX(_cfg.min_h, 1));
    if (frameless) {
        /* Keeps the rounded corners, shadow and resize edges of a real
         * window, with the title bar and its buttons hidden. */
        _window.titlebarAppearsTransparent = YES;
        _window.titleVisibility = NSWindowTitleHidden;
        [_window standardWindowButton:NSWindowCloseButton].hidden = YES;
        [_window standardWindowButton:NSWindowMiniaturizeButton].hidden = YES;
        [_window standardWindowButton:NSWindowZoomButton].hidden = YES;
    } else if (vibrancy) {
        _window.titlebarAppearsTransparent = YES; /* unified title bar */
    }
    if (_cfg.transparent) {
        _window.opaque = NO;
        _window.backgroundColor = NSColor.clearColor;
    }

    NSView *root;
    if (vibrancy) {
        NSVisualEffectView *fx = [[NSVisualEffectView alloc] initWithFrame:rect];
        fx.material = NSVisualEffectMaterialUnderWindowBackground;
        fx.blendingMode = NSVisualEffectBlendingModeBehindWindow;
        fx.state = NSVisualEffectStateFollowsWindowActiveState;
        root = fx;
    } else {
        root = [[NSView alloc] initWithFrame:rect];
    }
    _window.contentView = root;
    if (vibrancy && !frameless) {
        /* The page sits below the title bar, so grow the window to keep the
         * configured size for the page itself. */
        CGFloat bar = NSHeight(_window.frame) -
                      NSHeight(_window.contentLayoutRect);
        if (bar > 0) [_window setContentSize:NSMakeSize(w, h + bar)];
    }
    if (_headless) {
        [self configureHeadlessWindow];
    } else {
        [_window center];
        [self showEarly];
    }
}

- (void)buildWebView
{
    NSView *root = _window.contentView;
    BOOL vibrancy = _cfg.vibrancy && !_headless;
    WKWebViewConfiguration *conf = [WKWebViewConfiguration new];
    WKUserContentController *ucc = conf.userContentController;
    [conf setURLSchemeHandler:self forURLScheme:@"bezel"];
    [ucc addUserScript:[[WKUserScript alloc]
                             initWithSource:@(bezel__runtime_js)
                              injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                           forMainFrameOnly:YES]];
    if (bezel__g.diag)
        [ucc addUserScript:[[WKUserScript alloc]
                                 initWithSource:@(bezel__diag_js)
                                  injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                               forMainFrameOnly:YES]];
    [ucc addScriptMessageHandler:self name:@"bezel"];
    if (_headless) /* agent runs leave nothing behind on disk */
        conf.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    if (_cfg.devtools)
        [conf.preferences setValue:@YES forKey:@"developerExtrasEnabled"];

    _webView = [[WKWebView alloc] initWithFrame:root.bounds configuration:conf];
    _webView.navigationDelegate = self;
    _webView.UIDelegate = self;
    _webView.allowsLinkPreview = NO;
    if (@available(macOS 13.3, *)) _webView.inspectable = _cfg.devtools != 0;
    if (_cfg.transparent || vibrancy || _backdrop)
        [_webView setValue:@NO forKey:@"drawsBackground"];

    _webView.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:_webView];
    /* With a unified title bar the page starts below it; frameless pages get
     * the whole window. */
    NSLayoutYAxisAnchor *top = root.topAnchor;
    if (vibrancy && !_cfg.frameless)
        top = ((NSLayoutGuide *)_window.contentLayoutGuide).topAnchor;
    [NSLayoutConstraint activateConstraints:@[
        [_webView.topAnchor constraintEqualToAnchor:top],
        [_webView.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [_webView.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [_webView.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
    ]];
    /* AppKit picks this itself for a window shown after the page. */
    if (_revealed) [_window makeFirstResponder:_webView];
}

/* Headless windows are real, on-screen windows that are fully transparent,
 * click-through and behind everything else. WebKit then treats the page as
 * visible, so requestAnimationFrame, timers and CSS animations run exactly as
 * they do for a user. A window that is off-screen or never ordered in reports
 * document.visibilityState "hidden" and never fires requestAnimationFrame. */
- (void)configureHeadlessWindow
{
    _window.alphaValue = 0;
    _window.hasShadow = NO;
    _window.ignoresMouseEvents = YES;
    _window.excludedFromWindowsMenu = YES;
    _window.collectionBehavior = NSWindowCollectionBehaviorTransient |
                                 NSWindowCollectionBehaviorIgnoresCycle |
                                 NSWindowCollectionBehaviorStationary;
    [_window orderBack:nil];
}

/* ---- bezel://app assets ------------------------------------------------ */

- (void)webView:(WKWebView *)webView startURLSchemeTask:(id<WKURLSchemeTask>)task
{
    NSURLRequest *req = task.request;
    NSURL *url = req.URL;
    NSString *method = req.HTTPMethod ?: @"GET";
    BOOL head = [method isEqualToString:@"HEAD"];
    const BezelAsset *asset = NULL;
    int status = 405;
    NSData *body;
    NSMutableDictionary<NSString *, NSString *> *headers = [@{
        @"Cache-Control" : @"no-store",
        @"X-Content-Type-Options" : @"nosniff",
    } mutableCopy];

    if (head || [method isEqualToString:@"GET"])
        status = bezel__resolve_url(url.absoluteString.UTF8String, &asset);

    if (status == 200) {
        size_t first = 0, last = asset->len ? asset->len - 1 : 0, n;
        const char *range = [req valueForHTTPHeaderField:@"Range"].UTF8String;
        if (bezel__parse_range(range, asset->len, &first, &last)) {
            status = 206;
            headers[@"Content-Range"] = [NSString
                stringWithFormat:@"bytes %zu-%zu/%zu", first, last, asset->len];
        }
        n = asset->len ? last - first + 1 : 0;
        /* Zero-copy: the asset bytes live for the whole process. */
        body = n ? [NSData dataWithBytesNoCopy:(void *)(asset->bytes + first)
                                        length:n
                                  freeWhenDone:NO]
                 : [NSData data];
        headers[@"Content-Type"] =
            BZStr(asset->mime) ?: @"application/octet-stream";
        headers[@"Accept-Ranges"] = @"bytes";
        if (asset->is_html && *bezel__csp()) {
            NSString *csp = BZStr(bezel__csp());
            if (csp) headers[@"Content-Security-Policy"] = csp;
        }
    } else {
        NSString *text = status == 404 ? @"404 Not Found"
                       : status == 400 ? @"400 Bad Request"
                                       : @"405 Method Not Allowed";
        body = [text dataUsingEncoding:NSUTF8StringEncoding];
        headers[@"Content-Type"] = @"text/plain; charset=utf-8";
        if (bezel__g.diag || [url isEqual:_entry])
            fprintf(stderr, "[bezel:asset] %d %s\n", status,
                    url.absoluteString.UTF8String ?: "");
        if (!_loaded && [url isEqual:_entry]) _failed = YES;
    }
    headers[@"Content-Length"] =
        [NSString stringWithFormat:@"%lu", (unsigned long)body.length];

    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:url
                                                          statusCode:status
                                                         HTTPVersion:@"HTTP/1.1"
                                                        headerFields:headers];
    @try {
        [task didReceiveResponse:resp];
        if (!head) [task didReceiveData:body];
        [task didFinish];
    } @catch (NSException *e) {
        /* WebKit throws if the task was stopped first; nothing to undo. */
    }
}

- (void)webView:(WKWebView *)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task
{
    /* Tasks are answered synchronously, so there is never one in flight. */
}

/* ---- IPC --------------------------------------------------------------- */

- (void)userContentController:(WKUserContentController *)ucc
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    WKFrameInfo *frame = message.frameInfo;
    WKSecurityOrigin *o = frame.securityOrigin;
    NSString *origin = o.port
        ? [NSString stringWithFormat:@"%@://%@:%ld", o.protocol, o.host,
                                     (long)o.port]
        : [NSString stringWithFormat:@"%@://%@", o.protocol, o.host];
    const char *text;
    char *reply;

    if (!frame.isMainFrame || !bezel__origin_trusted(origin.UTF8String)) {
        fprintf(stderr, "bezel: dropped IPC message from untrusted %s %s\n",
                frame.isMainFrame ? "origin" : "subframe",
                origin.UTF8String ?: "");
        return;
    }
    if (![message.body isKindOfClass:NSString.class]) return;
    text = [(NSString *)message.body UTF8String];
    if (!text) return;
    reply = bezel__dispatch(text);
    if (reply) {
        NSString *js = BZStr(reply);
        bezel_free(reply);
        if (js) [_webView evaluateJavaScript:js completionHandler:nil];
    }
}

/* ---- navigation -------------------------------------------------------- */

- (void)openExternally:(NSURL *)url
{
    NSString *scheme = url.scheme.lowercaseString;
    if (_headless) return;
    if ([scheme isEqualToString:@"https"] || [scheme isEqualToString:@"http"] ||
        [scheme isEqualToString:@"mailto"])
        [[NSWorkspace sharedWorkspace] openURL:url];
}

/* The main frame only ever shows trusted origins, so the bridge is never
 * exposed to remote content. Links the user clicks to anywhere else open in
 * the default browser. */
- (void)webView:(WKWebView *)webView
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decide
{
    NSURL *url = action.request.URL;
    const char *u = url.absoluteString.UTF8String;
    BOOL trusted = u && (bezel__origin_trusted(u) || !strcmp(u, "about:blank"));
    BOOL clicked = action.navigationType == WKNavigationTypeLinkActivated;

    if (action.targetFrame && !action.targetFrame.isMainFrame) {
        decide(WKNavigationActionPolicyAllow); /* frames answer to the CSP */
        return;
    }
    if (!action.targetFrame) { /* target=_blank or window.open */
        decide(WKNavigationActionPolicyCancel);
        if (trusted) [webView loadRequest:action.request];
        else if (clicked) [self openExternally:url];
        return;
    }
    if (trusted) {
        decide(WKNavigationActionPolicyAllow);
        return;
    }
    decide(WKNavigationActionPolicyCancel);
    if (clicked) [self openExternally:url];
    else fprintf(stderr, "bezel: blocked navigation to %s\n", u ?: "(null)");
}

- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)nav
{
    [self firstLoadSettled:nil];
}

- (void)webView:(WKWebView *)webView
    didFailProvisionalNavigation:(WKNavigation *)nav
                       withError:(NSError *)error
{
    [self firstLoadSettled:error];
}

- (void)webView:(WKWebView *)webView
    didFailNavigation:(WKNavigation *)nav
            withError:(NSError *)error
{
    [self firstLoadSettled:error];
}

- (void)firstLoadSettled:(NSError *)error
{
    /* -999 and 102 are our own policy cancelling a navigation. */
    if (error && (error.code == NSURLErrorCancelled || error.code == 102))
        return;
    if (error)
        fprintf(stderr, "bezel: page load failed: %s\n",
                error.localizedDescription.UTF8String ?: "");
    if (_loaded) return;
    _loaded = YES;
    if (error) _failed = YES;
    [self revealWindow];
    if (_backdrop && !error) {
        /* The page has its own background again once it has been drawn, so a
         * later page without one is white, as in any browser. */
        __weak BezelApp *weak = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                       dispatch_get_main_queue(), ^{
                           [weak.webView setValue:@YES
                                           forKey:@"drawsBackground"];
                       });
    }
    [self runTasks];
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)webView
{
    fprintf(stderr, "bezel: the web content process exited unexpectedly\n");
    if (_headless || _tasksPending) {
        _failed = YES;
        [self stopWithCode:BEZEL_EXIT_FAILED];
    } else {
        [webView reload];
    }
}

/* ---- JavaScript dialogs and file inputs -------------------------------- */

- (WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features
{
    return nil; /* single window; the navigation policy already handled it */
}

- (void)webView:(WKWebView *)webView
    runJavaScriptAlertPanelWithMessage:(NSString *)message
                      initiatedByFrame:(WKFrameInfo *)frame
                     completionHandler:(void (^)(void))done
{
    if (_headless) {
        fprintf(stderr, "[bezel:js:alert] %s\n", message.UTF8String ?: "");
        done();
        return;
    }
    NSAlert *alert = [NSAlert new];
    alert.messageText = _appName;
    alert.informativeText = message ?: @"";
    [alert beginSheetModalForWindow:_window
                  completionHandler:^(NSModalResponse r) { done(); }];
}

- (void)webView:(WKWebView *)webView
    runJavaScriptConfirmPanelWithMessage:(NSString *)message
                        initiatedByFrame:(WKFrameInfo *)frame
                       completionHandler:(void (^)(BOOL))done
{
    if (_headless) {
        fprintf(stderr, "[bezel:js:confirm] %s\n", message.UTF8String ?: "");
        done(NO);
        return;
    }
    NSAlert *alert = [NSAlert new];
    alert.messageText = _appName;
    alert.informativeText = message ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:_window
                  completionHandler:^(NSModalResponse r) {
                      done(r == NSAlertFirstButtonReturn);
                  }];
}

- (void)webView:(WKWebView *)webView
    runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt
                              defaultText:(NSString *)defaultText
                         initiatedByFrame:(WKFrameInfo *)frame
                        completionHandler:(void (^)(NSString *))done
{
    if (_headless) {
        fprintf(stderr, "[bezel:js:prompt] %s\n", prompt.UTF8String ?: "");
        done(nil);
        return;
    }
    NSAlert *alert = [NSAlert new];
    NSTextField *field =
        [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 280, 24)];
    field.stringValue = defaultText ?: @"";
    alert.messageText = _appName;
    alert.informativeText = prompt ?: @"";
    alert.accessoryView = field;
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:_window
                  completionHandler:^(NSModalResponse r) {
                      done(r == NSAlertFirstButtonReturn ? field.stringValue
                                                         : nil);
                  }];
}

- (void)webView:(WKWebView *)webView
    runOpenPanelWithParameters:(WKOpenPanelParameters *)parameters
              initiatedByFrame:(WKFrameInfo *)frame
             completionHandler:(void (^)(NSArray<NSURL *> *))done
{
    if (_headless) {
        done(nil);
        return;
    }
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = parameters.allowsDirectories;
    panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
    [panel beginSheetModalForWindow:_window
                  completionHandler:^(NSModalResponse r) {
                      done(r == NSModalResponseOK ? panel.URLs : nil);
                  }];
}

/* ---- startup eval and screenshot --------------------------------------- */

- (void)runTasks
{
    if (!_hasTasks) return;
    if (_failed) { /* nothing useful to evaluate or capture */
        [self tasksFinished];
        return;
    }
    if (_evalJS) [self runEval];
    else [self runScreenshot];
}

/* The source runs as the body of an async function. When it parses as one
 * expression its value is the result; otherwise it is a statement list and
 * must use `return`. The parse check happens in a throwaway JavaScriptCore
 * context, so a rejected form never raises an error event in the page. */
static NSString *BZSyntaxError(NSString *functionBody)
{
    NSString *probe = [NSString
        stringWithFormat:@"(async function(){\n%@\n})", functionBody];
    NSString *message = nil;
    JSGlobalContextRef ctx = JSGlobalContextCreate(NULL);
    JSStringRef script =
        JSStringCreateWithCFString((__bridge CFStringRef)probe);
    JSValueRef exception = NULL;
    if (!JSCheckScriptSyntax(ctx, script, NULL, 0, &exception)) {
        JSStringRef text = exception
            ? JSValueToStringCopy(ctx, exception, NULL) : NULL;
        if (text)
            message = CFBridgingRelease(
                JSStringCopyCFString(kCFAllocatorDefault, text));
        if (text) JSStringRelease(text);
        if (!message) message = @"SyntaxError";
    }
    JSStringRelease(script);
    JSGlobalContextRelease(ctx);
    return message;
}

- (void)runEval
{
    /* "await f();" still counts as an expression. */
    NSString *expr = [_evalJS substringToIndex:[self exprLength:_evalJS]];
    NSString *inner = [NSString stringWithFormat:@"return (\n%@\n);", expr];
    if (BZSyntaxError(inner)) {
        NSString *message = BZSyntaxError(_evalJS);
        if (message) {
            fprintf(stderr, "bezel: eval failed: %s\n",
                    message.UTF8String ?: "");
            _failed = YES;
            [self runScreenshot];
            return;
        }
        inner = _evalJS;
    }
    NSString *body = [NSString stringWithFormat:
        @"%@\nconst __v = await (async function(){\n%@\n})();\n"
         "const __s = JSON.stringify(__v);\n"
         "return __s === undefined ? 'null' : __s;",
        BZStr(bezel__g.prelude) ?: @"", inner];
    __weak BezelApp *weak = self;
    [_webView callAsyncJavaScript:body
                        arguments:nil
                          inFrame:nil
                   inContentWorld:WKContentWorld.pageWorld
                completionHandler:^(id result, NSError *error) {
                    [weak evalFinished:result error:error];
                }];
}

- (NSUInteger)exprLength:(NSString *)src
{
    NSCharacterSet *junk =
        [NSCharacterSet characterSetWithCharactersInString:@"; \t\r\n"];
    NSUInteger n = src.length;
    while (n && [junk characterIsMember:[src characterAtIndex:n - 1]]) n--;
    return n;
}

- (void)evalFinished:(id)result error:(NSError *)error
{
    if (error) {
        NSString *msg = error.userInfo[@"WKJavaScriptExceptionMessage"]
                            ?: error.localizedDescription;
        fprintf(stderr, "bezel: eval failed: %s\n", msg.UTF8String ?: "");
        _failed = YES;
    } else {
        NSString *json = [result isKindOfClass:NSString.class] ? result
                                                               : @"null";
        bezel__eval_done(json.UTF8String ?: "null");
    }
    [self runScreenshot];
}

- (void)runScreenshot
{
    if (!_shotPath) {
        [self tasksFinished];
        return;
    }
    __weak BezelApp *weak = self;
    [self snapshotToPath:_shotPath
              completion:^(BOOL ok) {
                  BezelApp *me = weak;
                  if (!me) return;
                  if (!ok) me->_failed = YES;
                  [me tasksFinished];
              }];
}

- (void)tasksFinished
{
    _tasksPending = NO;
    if (_headless)
        [self stopWithCode:_failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK];
}

- (void)snapshotToPath:(NSString *)path completion:(void (^)(BOOL ok))done
{
    WKSnapshotConfiguration *conf = [WKSnapshotConfiguration new];
    conf.afterScreenUpdates = YES;
    [_webView takeSnapshotWithConfiguration:conf
                          completionHandler:^(NSImage *image, NSError *error) {
        BOOL ok = NO;
        CGImageRef cg = [image CGImageForProposedRect:NULL
                                              context:nil
                                                hints:nil];
        if (cg) {
            NSBitmapImageRep *rep =
                [[NSBitmapImageRep alloc] initWithCGImage:cg];
            NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG
                                            properties:@{}];
            ok = png.length > 0 && [png writeToFile:path
                                            options:NSDataWritingAtomic
                                              error:NULL];
        }
        if (!ok)
            fprintf(stderr, "bezel: screenshot to %s failed: %s\n",
                    path.UTF8String ?: "",
                    error ? (error.localizedDescription.UTF8String ?: "")
                          : "could not encode or write the PNG");
        done(ok);
    }];
}

@end

/* ---- C API ------------------------------------------------------------- */

int bezel_run(const BezelWindowConfig *cfg, const char *entry_url,
              const char *startup_eval_js, const char *screenshot_path,
              int auto_exit_ms)
{
    @autoreleasepool {
        BezelWindowConfig defaults = BEZEL_WINDOW_CONFIG_DEFAULT;
        NSString *eval = BZStr(startup_eval_js);
        NSString *shot = BZStr(screenshot_path);
        NSURL *entry;
        int code;

        if (!cfg) cfg = &defaults;
        if (![NSThread isMainThread]) {
            fprintf(stderr, "bezel: bezel_run must be called on the main thread\n");
            return BEZEL_EXIT_USAGE;
        }
        if (gApp) {
            fprintf(stderr, "bezel: bezel_run is already running\n");
            return BEZEL_EXIT_USAGE;
        }
        if ((startup_eval_js && !eval) || (screenshot_path && !shot)) {
            fprintf(stderr, "bezel: arguments must be valid UTF-8\n");
            return BEZEL_EXIT_USAGE;
        }
        entry = [NSURL URLWithString:BZStr(bezel__set_entry(entry_url)) ?: @""];
        if (!entry.scheme) {
            fprintf(stderr, "bezel: invalid entry URL\n");
            return BEZEL_EXIT_USAGE;
        }
        bezel__g.headless = cfg->headless != 0;
        bezel__g.diag = cfg->headless || cfg->devtools;

        NSApplication *app = [NSApplication sharedApplication];
        gApp = [[BezelApp alloc] initWithConfig:cfg
                                          entry:entry
                                           eval:eval.length ? eval : nil
                                     screenshot:shot.length ? shot : nil
                                     autoExitMs:auto_exit_ms];
        [app setActivationPolicy:cfg->headless
                                     ? NSApplicationActivationPolicyAccessory
                                     : NSApplicationActivationPolicyRegular];
        app.delegate = gApp;
        /* Before the run loop, so the window does not wait for the event that
         * tells AppKit the launch has finished. */
        [gApp start];
        [app run];

        code = gApp.exitCode;
        [gApp teardown];
        app.delegate = nil;
        gApp = nil;
        fflush(stdout);
        return code;
    }
}

void bezel_quit(int exit_code)
{
    BZOnMain(^{ [gApp stopWithCode:exit_code]; });
}

int bezel_eval_js(const char *js)
{
    NSString *source = BZStr(js);
    if (!source) return -1;
    if ([NSThread isMainThread] && !gApp.webView) return -1;
    BZOnMain(^{ [gApp.webView evaluateJavaScript:source completionHandler:nil]; });
    return 0;
}

int bezel_emit_event(const char *name, const char *json)
{
    char *js = bezel__event_js(name, json);
    int rc = js ? bezel_eval_js(js) : -1;
    bezel_free(js);
    return rc;
}

int bezel_window_set_title(const char *title)
{
    NSString *t = BZStr(title);
    __block int rc = -1;
    if (!t) return -1;
    BZOnMainSync(^{
        if (gApp.window) {
            gApp.window.title = t;
            rc = 0;
        }
    });
    return rc;
}

static char *BZRunPanel(NSSavePanel *panel, const char *title)
{
    NSString *t = BZStr(title);
    if (t.length) {
        panel.title = t;
        panel.message = t; /* modern panels hide the title bar text */
    }
    return [panel runModal] == NSModalResponseOK ? BZDup(panel.URL.path) : NULL;
}

char *bezel_dialog_open_file(const char *title, const char *extensions_csv)
{
    __block char *path = NULL;
    if (bezel__g.headless) return NULL;
    BZOnMainSync(^{
        [NSApplication sharedApplication];
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        NSMutableArray<UTType *> *types = [NSMutableArray array];
        for (NSString *raw in
             [BZStr(extensions_csv) componentsSeparatedByString:@","]) {
            NSString *ext = [raw stringByTrimmingCharactersInSet:
                [NSCharacterSet characterSetWithCharactersInString:@" ."]];
            UTType *type = ext.length ? [UTType typeWithFilenameExtension:ext]
                                      : nil;
            if (type) [types addObject:type];
        }
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        if (types.count) panel.allowedContentTypes = types;
        path = BZRunPanel(panel, title);
    });
    return path;
}

char *bezel_dialog_save_file(const char *title, const char *default_name)
{
    __block char *path = NULL;
    if (bezel__g.headless) return NULL;
    BZOnMainSync(^{
        [NSApplication sharedApplication];
        NSSavePanel *panel = [NSSavePanel savePanel];
        NSString *name = BZStr(default_name);
        panel.canCreateDirectories = YES;
        if (name.length) panel.nameFieldStringValue = name.lastPathComponent;
        path = BZRunPanel(panel, title);
    });
    return path;
}

char *bezel_clipboard_get(void)
{
    __block char *text = NULL;
    BZOnMainSync(^{
        text = BZDup([[NSPasteboard generalPasteboard]
            stringForType:NSPasteboardTypeString]);
    });
    return text;
}

int bezel_clipboard_set(const char *text)
{
    NSString *s = BZStr(text);
    __block BOOL ok = NO;
    if (!s) return -1;
    BZOnMainSync(^{
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        ok = [pb setString:s forType:NSPasteboardTypeString];
    });
    return ok ? 0 : -1;
}

int bezel_tray_set(const char *title, const char *tooltip)
{
    NSString *t = BZStr(title), *tip = BZStr(tooltip);
    BZOnMain(^{ BZApplyTray(t, tip); });
    return 0;
}

int bezel_screenshot_png(const char *out_path)
{
    NSString *path = BZStr(out_path);
    __block int state = 0; /* 0 pending, 1 written, -1 failed */

    if (!path.length) return -1;
    if ([NSThread isMainThread]) {
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:10.0];
        if (!gApp.webView) return -1;
        [gApp snapshotToPath:path
                  completion:^(BOOL ok) { state = ok ? 1 : -1; }];
        /* The snapshot completes on this thread, so keep its loop turning. */
        while (state == 0 && deadline.timeIntervalSinceNow > 0)
            [[NSRunLoop currentRunLoop]
                   runMode:NSDefaultRunLoopMode
                beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    } else {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!gApp.webView) {
                state = -1;
                dispatch_semaphore_signal(sem);
                return;
            }
            [gApp snapshotToPath:path
                      completion:^(BOOL ok) {
                          state = ok ? 1 : -1;
                          dispatch_semaphore_signal(sem);
                      }];
        });
        dispatch_semaphore_wait(
            sem, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
    }
    return state == 1 ? 0 : -1;
}
