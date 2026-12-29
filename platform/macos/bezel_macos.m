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
 *
 * Windows: the main window's parts are BezelApp's own; every window, the main
 * one included, has a BezelPane that the delegates look up by window or web
 * view. The API is described in docs/desktop.md.
 */
#import <Cocoa/Cocoa.h>
#import <JavaScriptCore/JavaScriptCore.h>
#import <QuartzCore/CATransaction.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>
#import <objc/runtime.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Nothing here is hot enough to be worth unrolled loops in every app. */
#pragma clang attribute push(__attribute__((minsize)),                       \
                             apply_to = any(function, objc_method))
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

/* Set once the run loop has ended: nothing sent to the main thread runs then. */
static _Atomic BOOL gEnded;

/* Off the main thread this waits for the run loop to take the block, but not
 * for a loop that has ended: a thread stuck here could never be joined. The
 * block has not run then, so callers start from their failure value. */
static void BZOnMainSync(dispatch_block_t block)
{
    if ([NSThread isMainThread]) {
        block();
        return;
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block atomic_int taken = 0; /* by the main thread, or by giving up */
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!atomic_exchange(&taken, 1)) block();
        dispatch_semaphore_signal(done);
    });
    while (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW,
                                                       50 * NSEC_PER_MSEC)))
        if (gEnded && !atomic_exchange(&taken, 1)) return;
}

static id BZParse(const char *json)
{
    NSData *d = json ? [BZStr(json) dataUsingEncoding:NSUTF8StringEncoding] : nil;
    return d ? [NSJSONSerialization
                   JSONObjectWithData:d
                              options:NSJSONReadingFragmentsAllowed
                                error:NULL]
             : nil;
}

static NSString *BZJSON(id value)
{
    NSData *d = value ? [NSJSONSerialization
                            dataWithJSONObject:value
                                       options:NSJSONWritingFragmentsAllowed
                                         error:NULL]
                      : nil;
    return d ? [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]
             : @"null";
}

/* Typed reads of an options object; a wrong type counts as absent. */
static NSNumber *BZNum(NSDictionary *o, NSString *key)
{
    id v = o[key];
    return [v isKindOfClass:NSNumber.class] ? v : nil;
}
static NSString *BZText(NSDictionary *o, NSString *key)
{
    id v = o[key];
    return [v isKindOfClass:NSString.class] ? v : nil;
}
static BOOL BZFlag(NSDictionary *o, NSString *key, BOOL fallback)
{
    NSNumber *n = BZNum(o, key);
    return n ? n.boolValue : fallback;
}

/* ------------------------------------------------------------------------ */

@interface BezelPane : NSObject {
@public
    BOOL closeGuard, maximized, fullscreen, minimized, visible, onTop, closed;
    BOOL noFetch; /* its page cannot fetch large values */
    int crashes;
    NSTimeInterval crashSince;
    NSRect restore; /* the frame before a headless maximize */
}
@property(nonatomic, copy) NSString *label;
@property(nonatomic) uint32_t serial;
@property(nonatomic, strong) NSWindow *window;
@property(nonatomic, strong) WKWebView *webView;
@property(nonatomic, strong) NSVisualEffectView *effect;
@property(nonatomic, copy) NSString *material, *materialState;
@property(nonatomic, copy) NSDictionary *options;
@property(nonatomic, strong) NSURL *url; /* its first page */
@end
@implementation BezelPane
@end

/* A window with nothing of the system (`borderless`). AppKit gives one without a
 * title bar no keyboard focus unless it asks for it. */
@interface BezelPlainWindow : NSWindow
@end
@implementation BezelPlainWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

/* How long an app that refused `quit-requested` may take to quit at the end of
 * the session, in seconds. macOS itself gives up after about a minute. */
#ifndef BEZEL_SESSION_WAIT
#define BEZEL_SESSION_WAIT 20
#endif

/* A web view that keeps file drags for the app: the page gets their paths. */
@interface BezelDropView : WKWebView {
    BOOL _hasDragPos;
    NSPoint _lastDragPos;
}
@end

@interface BezelApp : NSObject <NSApplicationDelegate, NSWindowDelegate,
                                WKNavigationDelegate, WKUIDelegate,
                                WKScriptMessageHandler, WKURLSchemeHandler>
@property(nonatomic, readonly) int exitCode;
@property(nonatomic, readonly) BOOL headless;
@property(nonatomic, readonly) BOOL started;
@property(nonatomic, readonly) BOOL stopping;
@property(nonatomic, readonly) BOOL sessionEnds; /* macOS waits for the app before a logout, restart or shutdown */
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
- (BezelPane *)paneNamed:(NSString *)label;
- (BezelPane *)paneSerial:(uint32_t)serial;
- (NSArray<BezelPane *> *)panes;
- (char *)windowOp:(NSString *)op label:(NSString *)label args:(NSDictionary *)args;
- (BOOL)notify:(BezelPane *)pane event:(NSString *)event
        detail:(NSDictionary *)detail page:(BOOL)page;
- (void)buildMenu;
- (void)deliverInstances;
@end

static BezelApp *gApp;
static int BZEvalWindow(uint32_t serial, const char *js);
static NSStatusItem *gStatusItem;
static NSMutableDictionary *gTray; /* what the tray item should be; nil: none */
static NSMenu *gTrayMenu;
/* Set by the first change of the tray, so that the linker leaves the tray out
 * of an app that never calls it. */
static void (*volatile gApplyTray)(void); /* volatile: or it is inlined */
static BOOL gNoDock;
static NSApplicationActivationPolicy BZPolicy(BOOL headless);
/* Large values waiting for their page to fetch them: token -> [serial, data,
 * is raw bytes]. Main thread only. */
static NSMutableDictionary<NSString *, NSArray *> *gBlobs;
#define BZ_GONE "bezel: a large value could not be fetched"
#define BZ_NO_BYTES                                                           \
    "bezel: this page cannot fetch from the app, so it cannot get raw bytes"
static NSDictionary *gMainOptions;
static BezelWindowHandler gWindowHandler;
static void *gWindowCtx;
static NSMutableArray<NSArray *> *gMenuItems; /* menu,id,title,key,modifiers */
static NSDictionary *gMenuOptions;
static NSMutableArray<NSString *> *gInstances; /* launches not yet delivered */
static dispatch_source_t gInstanceSource;
static void BZStopInstanceListener(void)
{
    if (!gInstanceSource) return;
    dispatch_source_cancel(gInstanceSource);
    gInstanceSource = nil;
}
static uint32_t gMedia;
static BOOL gRestart;
/* Set for the one new process a headless run may start. */
#define BZ_RESTARTED "BEZEL_HEADLESS_RESTARTED"

static BOOL BZMediaAllowed(uint32_t need, BOOL mainFrame, NSString *origin)
{
    return mainFrame && (gMedia & need) == need &&
           bezel__origin_trusted(origin.UTF8String);
}

/* ---- tray item ---------------------------------------------------------- */

static NSString *BZKey(NSString *accelerator, NSUInteger *mods);

/* A bundled resource, an embedded asset or an absolute path, at menu bar size. */
static NSImage *BZTrayImage(NSString *name)
{
    NSImage *image = nil;
    char norm[BEZEL__PATH_MAX];
    char *path = name.isAbsolutePath ? NULL : bezel_resource_path(name.UTF8String);
    if (name.isAbsolutePath || path) {
        image = [[NSImage alloc]
            initWithContentsOfFile:path ? BZStr(path) : name];
        bezel_free(path);
    } else if (name.UTF8String &&
               !bezel__normalize_path(name.UTF8String, 0, norm, sizeof norm)) {
        const BezelAsset *a = bezel__find_asset(norm);
        if (a)
            image = [[NSImage alloc]
                initWithData:[NSData dataWithBytes:a->bytes length:a->len]];
    }
    if (!image.valid || image.size.height <= 0) return nil;
    if (image.size.height > 18)
        image.size = NSMakeSize(image.size.width * 18 / image.size.height, 18);
    return image;
}

static BOOL BZTrayItemsValid(id items, int depth)
{
    NSUInteger mods;
    if (![items isKindOfClass:NSArray.class] || depth > 3) return NO;
    for (NSDictionary *item in items) {
        if (![item isKindOfClass:NSDictionary.class]) return NO;
        if (BZFlag(item, @"separator", NO)) continue;
        if (!BZText(item, @"title")) return NO;
        if (item[@"items"]) {
            if (!BZTrayItemsValid(item[@"items"], depth + 1)) return NO;
        } else if (!BZText(item, @"id").length) {
            return NO;
        }
        if (item[@"accelerator"] && item[@"accelerator"] != NSNull.null &&
            (!BZText(item, @"accelerator") ||
             !BZKey(BZText(item, @"accelerator"), &mods)))
            return NO;
    }
    return YES;
}

static NSMenu *BZTrayMenu(NSArray *items)
{
    NSMenu *menu = [NSMenu new];
    menu.autoenablesItems = NO; /* "enabled" is the app's to say */
    for (NSDictionary *o in items) {
        NSUInteger mods = 0;
        if (BZFlag(o, @"separator", NO)) {
            [menu addItem:[NSMenuItem separatorItem]];
            continue;
        }
        NSString *key = o[@"accelerator"]
                            ? BZKey(BZText(o, @"accelerator"), &mods) : @"";
        NSMenuItem *item = [menu addItemWithTitle:BZText(o, @"title")
                                           action:NULL
                                    keyEquivalent:key ?: @""];
        item.keyEquivalentModifierMask = mods;
        item.enabled = BZFlag(o, @"enabled", YES);
        item.state = BZFlag(o, @"checked", NO) ? NSControlStateValueOn
                                               : NSControlStateValueOff;
        if (o[@"items"]) {
            item.submenu = BZTrayMenu(o[@"items"]);
        } else {
            item.representedObject = BZText(o, @"id");
            item.action = NSSelectorFromString(@"trayChosen:");
            item.target = gApp;
        }
    }
    return menu;
}

/* The menu of an app that has not chosen one. */
static NSMenu *BZTrayDefaultMenu(void)
{
    NSMenu *menu = [NSMenu new];
    NSMenuItem *show = [menu addItemWithTitle:@"Show Window"
                                       action:@selector(showMainWindow:)
                                keyEquivalent:@""];
    show.target = gApp;
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@""];
    return menu;
}

/* Icon, title and tooltip on the menu bar's button. */
static void BZTrayDress(NSButton *button, NSDictionary *tray, NSString *appName)
{
    NSImage *image = [tray[@"image"] copy];
    NSString *title = BZText(tray, @"title");
    image.template = BZFlag(tray, @"template", NO);
    if (!title.length) title = image ? @"" : appName;
    /* the image last: AppKit brings an old one back with a new title */
    button.title = title;
    button.imagePosition = !image ? NSNoImage
        : title.length ? NSImageLeading : NSImageOnly;
    button.image = image;
    button.toolTip = BZText(tray, @"tooltip");
}

/* Makes the menu bar show gTray. A headless run builds the menu only. */
static void BZApplyTray(void)
{
    if (!gApp.started) return; /* start applies it */
    NSArray *items = gTray[@"menu"];
    gTrayMenu = !gTray ? nil
        : !items ? BZTrayDefaultMenu()
        : items.count ? BZTrayMenu(items) : nil;
    if (gApp.headless) return;
    if (!gTray) {
        if (gStatusItem)
            [[NSStatusBar systemStatusBar] removeStatusItem:gStatusItem];
        gStatusItem = nil;
        return;
    }
    if (!gStatusItem) {
        gStatusItem = [[NSStatusBar systemStatusBar]
            statusItemWithLength:NSVariableStatusItemLength];
        gStatusItem.button.target = gApp;
        gStatusItem.button.action = NSSelectorFromString(@"trayClicked:");
        [gStatusItem.button sendActionOn:NSEventMaskLeftMouseDown |
                                         NSEventMaskRightMouseDown];
    }
    BZTrayDress(gStatusItem.button, gTray, gApp.appName);
}

/* Merges the keys of `change` into the tray; nil removes it. */
static void BZChangeTray(NSDictionary *change)
{
    BZOnMain(^{
        if (!change) {
            gTray = nil;
        } else {
            if (!gTray) gTray = [NSMutableDictionary dictionary];
            gApplyTray = BZApplyTray;
            for (NSString *key in change) {
                id value = change[key];
                if (value != NSNull.null) gTray[key] = value;
                else if ([key isEqualToString:@"menu"]) gTray[key] = @[];
                else [gTray removeObjectForKey:key];
            }
        }
        BZApplyTray();
    });
}

/* ---- window materials and buttons -------------------------------------- */

/* The number of a named NSVisualEffectView material, or nil. */
static NSNumber *BZMaterial(NSString *name)
{
    return name ? @{
        @"titlebar" : @(NSVisualEffectMaterialTitlebar),
        @"selection" : @(NSVisualEffectMaterialSelection),
        @"menu" : @(NSVisualEffectMaterialMenu),
        @"popover" : @(NSVisualEffectMaterialPopover),
        @"sidebar" : @(NSVisualEffectMaterialSidebar),
        @"headerView" : @(NSVisualEffectMaterialHeaderView),
        @"sheet" : @(NSVisualEffectMaterialSheet),
        @"windowBackground" : @(NSVisualEffectMaterialWindowBackground),
        @"hudWindow" : @(NSVisualEffectMaterialHUDWindow),
        @"fullScreenUI" : @(NSVisualEffectMaterialFullScreenUI),
        @"tooltip" : @(NSVisualEffectMaterialToolTip),
        @"contentBackground" : @(NSVisualEffectMaterialContentBackground),
        @"underWindowBackground" : @(NSVisualEffectMaterialUnderWindowBackground),
        @"underPageBackground" : @(NSVisualEffectMaterialUnderPageBackground),
    }[name] : nil;
}

static NSNumber *BZMaterialState(NSString *name)
{
    return name ? @{
        @"followsWindow" : @(NSVisualEffectStateFollowsWindowActiveState),
        @"active" : @(NSVisualEffectStateActive),
        @"inactive" : @(NSVisualEffectStateInactive),
    }[name] : nil;
}

/* Why the material or the level in window options is wrong, or nil. */
static NSString *BZOptionProblem(NSDictionary *o)
{
    NSNumber *level = BZNum(o, @"level");
    if (level && !(level.doubleValue >= 0 && level.doubleValue <= 25))
        return @"level is a number from 0 to 25"; /* 25: the menu bar's items */
    if (BZText(o, @"vibrancy") && !BZMaterial(BZText(o, @"vibrancy")))
        return @"unknown window material";
    if (BZText(o, @"vibrancyState") && !BZMaterialState(BZText(o, @"vibrancyState")))
        return @"vibrancyState is followsWindow, active or inactive";
    return nil;
}

static BOOL BZWantsMaterial(NSDictionary *o, BOOL fallback)
{
    return BZText(o, @"vibrancy") ? YES : BZFlag(o, @"vibrancy", fallback);
}

/* Captures AppKit's default center-to-center spacing between window buttons
 * once per window so a mid-layout notification (where AppKit moved close
 * before mini) never stretches or collapses the gap. */
static const void *kBZButtonStepKey = &kBZButtonStepKey;
static const void *kBZDimViewKey = &kBZDimViewKey;

static CGFloat BZButtonStep(NSWindow *w)
{
    NSNumber *saved = objc_getAssociatedObject(w, kBZButtonStepKey);
    if (saved) return saved.doubleValue;
    NSButton *close = [w standardWindowButton:NSWindowCloseButton];
    NSButton *mini = [w standardWindowButton:NSWindowMiniaturizeButton];
    NSButton *zoom = [w standardWindowButton:NSWindowZoomButton];
    CGFloat d1 = (mini && close) ? NSMinX(mini.frame) - NSMinX(close.frame) : 0;
    CGFloat d2 = (zoom && mini) ? NSMinX(zoom.frame) - NSMinX(mini.frame) : 0;
    CGFloat step = (d1 > 0 && (!zoom || fabs(d1 - d2) < 0.5)) ? d1 : 0;
    if (step <= 0) {
        static CGFloat sysStep = 0;
        if (sysStep <= 0) {
            NSWindow *probe = [[NSWindow alloc]
                initWithContentRect:NSMakeRect(0, 0, 200, 100)
                          styleMask:NSWindowStyleMaskTitled |
                                    NSWindowStyleMaskClosable |
                                    NSWindowStyleMaskMiniaturizable |
                                    NSWindowStyleMaskResizable
                            backing:NSBackingStoreBuffered
                              defer:NO];
            probe.releasedWhenClosed = NO;
            NSButton *c = [probe standardWindowButton:NSWindowCloseButton];
            NSButton *m = [probe standardWindowButton:NSWindowMiniaturizeButton];
            CGFloat d = (c && m) ? NSMinX(m.frame) - NSMinX(c.frame) : 0;
            sysStep = d > 0 ? d : 20.0;
        }
        step = sysStep;
    }
    objc_setAssociatedObject(w, kBZButtonStepKey, @(step),
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    return step;
}

/* Pass-through overlay that draws uniform Apple-matched gray circles over the
 * standard window buttons until the pointer hovers over the group. The real
 * buttons stay at alpha 0.01 (visually invisible, still hit-testable and
 * accessible) until hover, when they return to alpha 1.0 with full native
 * colors, hover glyphs, and the green button's window menu. */
@interface BZDimButtonsView : NSView {
    NSTrackingArea *_area;
}
@property (nonatomic, assign) BOOL hovered;
@property (nonatomic, copy) NSArray<NSValue *> *rects;
- (void)applyAlpha;
@end

@implementation BZDimButtonsView
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }

- (void)applyAlpha
{
    NSWindow *w = self.window;
    if (!w) return;
    BOOL full = (w.styleMask & NSWindowStyleMaskFullScreen) != 0;
    CGFloat a = (self.hovered || full || self.hidden) ? 1.0 : 0.01;
    for (NSWindowButton k = NSWindowCloseButton; k <= NSWindowZoomButton; k++) {
        NSButton *b = [w standardWindowButton:k];
        if (b && b.alphaValue != a) b.alphaValue = a;
    }
    [self setNeedsDisplay:YES];
}

- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    if (_area) [self removeTrackingArea:_area];
    _area = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:NSTrackingMouseEnteredAndExited |
                     NSTrackingActiveAlways |
                     NSTrackingInVisibleRect
               owner:self
            userInfo:nil];
    [self addTrackingArea:_area];
}

- (void)mouseEntered:(NSEvent *)event
{
    (void)event;
    if (!self.hovered) {
        self.hovered = YES;
        [self applyAlpha];
    }
}

- (void)mouseExited:(NSEvent *)event
{
    (void)event;
    if (self.window) {
        NSPoint pt = [self convertPoint:self.window.mouseLocationOutsideOfEventStream
                               fromView:nil];
        NSInteger top = [NSWindow windowNumberAtPoint:NSEvent.mouseLocation
                          belowWindowWithWindowNumber:0];
        if (top == self.window.windowNumber && [self mouse:pt inRect:self.bounds]) return;
    }
    if (self.hovered) {
        self.hovered = NO;
        [self applyAlpha];
    }
}

- (void)viewDidChangeEffectiveAppearance
{
    [super viewDidChangeEffectiveAppearance];
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
    if (self.hovered || self.hidden) return;
    NSAppearanceName best = [self.effectiveAppearance
        bestMatchFromAppearancesWithNames:@[
            NSAppearanceNameDarkAqua, NSAppearanceNameAqua
        ]];
    BOOL dark = [best isEqualToString:NSAppearanceNameDarkAqua];
    NSColor *fill = dark
        ? [NSColor colorWithWhite:1.0 alpha:0.20]
        : [NSColor colorWithWhite:0.0 alpha:0.16];
    NSColor *stroke = dark
        ? [NSColor colorWithWhite:1.0 alpha:0.14]
        : [NSColor colorWithWhite:0.0 alpha:0.10];
    CGFloat inset = 1.0;
    if (@available(macOS 26.0, *)) inset = 0.0;
    for (NSValue *v in self.rects) {
        NSRect raw = v.rectValue;
        CGFloat d = MIN(NSWidth(raw), NSHeight(raw));
        NSRect sq = NSMakeRect(NSMidX(raw) - d / 2.0, NSMidY(raw) - d / 2.0, d, d);
        NSRect r = NSInsetRect(sq, inset, inset);
        NSBezierPath *dot = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(r, 0.25, 0.25)];
        [fill setFill];
        [dot fill];
        dot.lineWidth = 0.5;
        [stroke setStroke];
        [dot stroke];
    }
}
@end

static void BZSyncDimButtons(NSWindow *w, NSDictionary *options)
{
    BOOL dim = BZFlag(options, @"trafficLightsDimmed", NO) &&
               BZFlag(options, @"trafficLights", YES);
    BZDimButtonsView *ov = objc_getAssociatedObject(w, kBZDimViewKey);
    NSButton *close = [w standardWindowButton:NSWindowCloseButton];
    NSButton *mini = [w standardWindowButton:NSWindowMiniaturizeButton];
    NSButton *zoom = [w standardWindowButton:NSWindowZoomButton];
    NSView *sv = close.superview;
    if (!dim || !close || !mini || !zoom || !sv) {
        if (ov) {
            ov.hidden = YES;
            [ov removeFromSuperview];
            objc_setAssociatedObject(w, kBZDimViewKey, nil,
                                     OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        }
        for (NSWindowButton k = NSWindowCloseButton; k <= NSWindowZoomButton; k++) {
            NSButton *b = [w standardWindowButton:k];
            if (b && b.alphaValue != 1.0) b.alphaValue = 1.0;
        }
        return;
    }
    NSView *rel = (zoom.superview == sv) ? zoom : nil;
    if (!ov) {
        ov = [[BZDimButtonsView alloc] initWithFrame:NSZeroRect];
        [sv addSubview:ov positioned:NSWindowAbove relativeTo:rel];
        objc_setAssociatedObject(w, kBZDimViewKey, ov,
                                 OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    } else if (ov.superview != sv) {
        [sv addSubview:ov positioned:NSWindowAbove relativeTo:rel];
    }
    BOOL full = (w.styleMask & NSWindowStyleMaskFullScreen) != 0;
    NSRect group = NSUnionRect(NSUnionRect(close.frame, mini.frame), zoom.frame);
    NSRect frame = NSInsetRect(group, -4.0, -4.0);
    if (!NSEqualRects(ov.frame, frame)) ov.frame = frame;
    NSMutableArray<NSValue *> *rects = [NSMutableArray arrayWithCapacity:3];
    for (NSButton *b in @[ close, mini, zoom ]) {
        if (!b.hidden) [rects addObject:[NSValue valueWithRect:[ov convertRect:b.frame fromView:sv]]];
    }
    BOOL wasHidden = ov.hidden;
    BOOL nowHidden = full || rects.count == 0;
    if (nowHidden || wasHidden) ov.hovered = NO;
    ov.rects = rects;
    ov.hidden = nowHidden;
    [ov applyAlpha];
}

/* Puts the window buttons `trafficLightPosition` {x, y} from the top left: x is
 * the left edge of the close button, and the title bar is y taller than a
 * button (as other shells count it, so an app keeps its numbers), with the
 * buttons centered vertically inside it. AppKit lays them out again now and
 * then (and on newer macOS pins them near the top of the taller bar); BezelApp
 * watches the frames and calls this again, moving only what is out of place. */
static void BZPlaceButtons(NSWindow *w, NSDictionary *options)
{
    NSDictionary *at = options[@"trafficLightPosition"];
    NSButton *close = [w standardWindowButton:NSWindowCloseButton];
    NSButton *mini = [w standardWindowButton:NSWindowMiniaturizeButton];
    NSButton *zoom = [w standardWindowButton:NSWindowZoomButton];
    NSView *sv = close.superview;
    NSView *bar = sv.superview;
    if (![at isKindOfClass:NSDictionary.class] || !close || !mini || !zoom ||
        !bar || (w.styleMask & NSWindowStyleMaskFullScreen)) {
        BZSyncDimButtons(w, options);
        return;
    }
    /* AppKit throws for a frame that is out of all bounds */
    CGFloat x = MAX(0, MIN(BZNum(at, @"x").doubleValue, 1000));
    CGFloat y = MAX(0, MIN(BZNum(at, @"y").doubleValue, 1000));
    CGFloat step = BZButtonStep(w);
    NSRect frame = bar.frame;
    frame.size.height = NSHeight(close.frame) + y;
    frame.origin.y = NSHeight(w.frame) - frame.size.height;
    if (!NSEqualRects(bar.frame, frame)) bar.frame = frame;
    NSRect svFrame = NSMakeRect(0, 0, NSWidth(bar.bounds), NSHeight(bar.bounds));
    if (!NSEqualRects(sv.frame, svFrame)) sv.frame = svFrame;
    CGFloat scale = w.backingScaleFactor > 0 ? w.backingScaleFactor : 1.0;
    int i = 0;
    for (NSButton *button in @[ close, mini, zoom ]) {
        CGFloat at_x = x + step * i++;
        CGFloat at_y = floor((NSHeight(sv.bounds) - NSHeight(button.frame)) * scale / 2.0) / scale;
        if (NSMinX(button.frame) != at_x || NSMinY(button.frame) != at_y)
            [button setFrameOrigin:NSMakePoint(at_x, at_y)];
    }
    BZSyncDimButtons(w, options);
}

/* Live window chrome geometry (traffic-light exclusion box + safe-area insets)
 * in top-left viewport coordinates. Works identically in interactive windows
 * and headless/mirror borderless windows so layout QA catches overlaps. */
static NSDictionary *BZChromeDict(NSWindow *w, NSDictionary *options, BOOL fullscreen)
{
    NSString *tb = BZText(options, @"titleBar") ?: @"standard";
    BOOL overlay = [tb isEqualToString:@"overlay"];
    BOOL visible = overlay && !fullscreen && BZFlag(options, @"trafficLights", YES);
    CGFloat bx = 0, by = 0, bw = 0, bh = 0, br = 0, bb = 0, barH = 0, sTop = 0, sLeft = 0;
    if (visible) {
        NSButton *c = [w standardWindowButton:NSWindowCloseButton];
        NSButton *m = [w standardWindowButton:NSWindowMiniaturizeButton];
        NSButton *z = [w standardWindowButton:NSWindowZoomButton];
        if (c && m && z && !c.hidden) {
            NSRect g = NSUnionRect(NSUnionRect(c.frame, m.frame), z.frame);
            NSRect r = [c.superview convertRect:g toView:nil];
            bx = NSMinX(r);
            by = NSHeight(w.frame) - NSMaxY(r);
            bw = NSWidth(r);
            bh = NSHeight(r);
            barH = NSHeight(c.superview.superview.frame);
        } else {
            CGFloat step = BZButtonStep(w), btn = 12.0;
            NSDictionary *at = [options[@"trafficLightPosition"] isKindOfClass:NSDictionary.class]
                                   ? options[@"trafficLightPosition"] : nil;
            bx = at ? MAX(0, MIN(BZNum(at, @"x").doubleValue, 1000)) : 7.0;
            barH = at ? (btn + MAX(0, MIN(BZNum(at, @"y").doubleValue, 1000))) : 28.0;
            by = floor((barH - btn) / 2.0);
            bw = step * 2.0 + btn;
            bh = btn;
        }
        br = bx + bw;
        bb = by + bh;
        sTop = ceil(MAX(barH, bb + by));
        sLeft = ceil(br + 12.0);
    }
    return @{
        @"titleBar" : tb,
        @"visible" : @(visible),
        @"fullscreen" : @(fullscreen),
        @"x" : @(bx),
        @"y" : @(by),
        @"width" : @(bw),
        @"height" : @(bh),
        @"right" : @(br),
        @"bottom" : @(bb),
        @"barHeight" : @(barH),
        @"safeTop" : @(sTop),
        @"safeLeft" : @(sLeft),
    };
}

static NSString *BZChromeApplyJS(NSDictionary *c)
{
    NSString *json = BZJSON(c);
    return [NSString stringWithFormat:
        @"(function(c){window.__bezelChrome=c;var r=document.documentElement;"
        "if(!r)return;var s=r.style;"
        "s.setProperty('--bezel-titlebar-height',c.barHeight+'px');"
        "s.setProperty('--bezel-traffic-lights-x',c.x+'px');"
        "s.setProperty('--bezel-traffic-lights-y',c.y+'px');"
        "s.setProperty('--bezel-traffic-lights-width',c.width+'px');"
        "s.setProperty('--bezel-traffic-lights-height',c.height+'px');"
        "s.setProperty('--bezel-traffic-lights-right',c.right+'px');"
        "s.setProperty('--bezel-traffic-lights-bottom',c.bottom+'px');"
        "s.setProperty('--bezel-safe-area-top',c.safeTop+'px');"
        "s.setProperty('--bezel-safe-area-left',c.safeLeft+'px');"
        "r.setAttribute('data-bezel-titlebar',c.titleBar);"
        "r.setAttribute('data-bezel-traffic-lights',c.visible?'visible':'hidden');"
        "r.setAttribute('data-bezel-fullscreen',c.fullscreen?'true':'false');"
        "})(%@);", json ?: @"{}"];
}

static const char kBZChromeCheckJS[] =
    "window.__bezelCheckChrome=function(){"
    "var c=window.__bezelChrome;if(!c||!c.visible)return{trafficLights:c||null,collisions:[]};"
    "var L=c.x-4,T=c.y-4,R=c.right+4,B=c.bottom+4,out=[],seen=new Set();"
    "function hit(r){return r.width>0.5&&r.height>0.5&&r.left<R&&r.right>L&&r.top<B&&r.bottom>T;}"
    "function vis(cs){return cs.display!=='none'&&cs.visibility!=='hidden'&&parseFloat(cs.opacity)>0.01;}"
    "function colorVis(col,st){return st&&st!=='none'&&col&&col!=='transparent'&&col!=='rgba(0, 0, 0, 0)';}"
    "function add(kind,el,txt){if(out.length>=10)return;"
    "var k=kind+':'+el.tagName+':'+(el.id||el.className||'')+':'+(txt||'');"
    "if(seen.has(k))return;seen.add(k);"
    "var r=el.getBoundingClientRect();"
    "out.push({kind:kind,tag:el.tagName.toLowerCase(),id:el.id||'',"
    "cls:typeof el.className==='string'?el.className.slice(0,80):'',"
    "text:(txt||'').slice(0,60),rect:{x:Math.round(r.left),y:Math.round(r.top),"
    "w:Math.round(r.width),h:Math.round(r.height)}});}"
    "var root=document.body;if(!root)return{trafficLights:c,collisions:[]};"
    "var els=root.querySelectorAll('*');"
    "for(var i=0;i<els.length&&out.length<10;i++){"
    "var el=els[i],r=el.getBoundingClientRect();"
    "if(r.width<0.5||r.height<0.5||r.top>B+4||r.left>R+4)continue;"
    "var cs=getComputedStyle(el);if(!vis(cs))continue;"
    "var tag=el.tagName;"
    "if(r.top<c.bottom&&r.bottom>c.y){"
    "var brw=parseFloat(cs.borderRightWidth)||0,blw=parseFloat(cs.borderLeftWidth)||0;"
    "if(brw>0&&colorVis(cs.borderRightColor,cs.borderRightStyle)&&r.right>c.x-2&&r.right<c.right+2)"
    "add('divider',el,'border-right@'+Math.round(r.right));"
    "if(blw>0&&colorVis(cs.borderLeftColor,cs.borderLeftStyle)&&r.left>c.x-2&&r.left<c.right+2)"
    "add('divider',el,'border-left@'+Math.round(r.left));}"
    "if(!hit(r))continue;"
    "if((tag==='BUTTON'||tag==='A'||tag==='INPUT'||tag==='SELECT'||tag==='TEXTAREA'||"
    "el.getAttribute('role')==='button'||(el.hasAttribute('tabindex')&&el.getAttribute('tabindex')!=='-1'))"
    "&&!el.hasAttribute('data-bezel-drag-region')&&r.width<innerWidth*0.9)"
    "add('interactive',el,(el.textContent||'').trim());"
    "if((tag==='IMG'||tag==='SVG'||tag==='CANVAS'||tag==='VIDEO')&&!(r.width>200&&r.height>200))"
    "add('media',el,'');"
    "for(var n=el.firstChild;n&&out.length<10;n=n.nextSibling){"
    "if(n.nodeType!==3||!n.nodeValue||!n.nodeValue.trim())continue;"
    "var rng=document.createRange();rng.selectNodeContents(n);"
    "var tr=rng.getBoundingClientRect();"
    "if(hit(tr))add('text',el,n.nodeValue.trim());}}"
    "return{trafficLights:c,collisions:out};};";

/* ---- large values ------------------------------------------------------ */

static NSString *BZScheme(void)
{
    NSString *origin = BZStr(bezel__origin());
    return [origin substringToIndex:[origin rangeOfString:@":"].location];
}

/* Sends the page a value as the function its script asks for it. The page
 * fetches it once from its own address. One that cannot (a development
 * server's, or one whose policy forbids it) gets JSON inside the script after
 * all, and no raw bytes. Main thread. */
static void BZSendBody(uint32_t serial, NSString *head, NSData *body, int bytes)
{
    BezelPane *pane = [gApp paneSerial:serial];
    WKWebView *view = pane.webView;
    NSString *token = nil, *value;
    if (!view) return;
    if (!pane->noFetch && bezel__has_origin(
            view.URL.absoluteString.UTF8String ?: "", bezel__origin())) {
        uint64_t r[2];
        arc4random_buf(r, sizeof r);
        token = [NSString stringWithFormat:@"%016llx%016llx", r[0], r[1]];
        if (!gBlobs) gBlobs = [NSMutableDictionary dictionary];
        gBlobs[token] = @[ @(serial), body, @(bytes) ];
        value = [NSString stringWithFormat:@"window.__bezel._f('%s/__bezel/%@',%d)",
                                           bezel__origin(), token, bytes];
    } else {
        if (!bytes)
            value = [[NSString alloc] initWithData:body
                                          encoding:NSUTF8StringEncoding];
        else
            value = nil;
        if (!value)
            value = [NSString stringWithFormat:@"Promise.reject(new Error('%s'))",
                                               bytes ? BZ_NO_BYTES : BZ_GONE];
    }
    /* False or an error: nobody took it (the page has gone, or has not begun,
     * or its process died), so nobody will fetch it. */
    [view evaluateJavaScript:[NSString stringWithFormat:
                                 @"%@function(){return(%@)});", head, value]
           completionHandler:^(id taken, NSError *error) {
               if (token && (error || ![taken isEqual:@YES]))
                   [gBlobs removeObjectForKey:token];
           }];
}

/* Registered as bezel__g.send_data. */
static int BZSendData(uint32_t serial, const char *head, const void *data,
                      size_t len, int bytes)
{
    NSData *body = [NSData dataWithBytes:data length:len];
    NSString *start = BZStr(head);
    if (!body || !start) return -1;
    BZOnMain(^{ BZSendBody(serial, start, body, bytes); });
    return 0;
}

/* Registered as bezel__g.take_data: the page's own fetch did not work, most
 * likely because of its policy, so it is not asked to fetch again. */
static char *BZTakeData(uint32_t serial, const char *payload)
{
    NSString *url = BZParse(payload);
    NSString *token = [url isKindOfClass:NSString.class] ? url.lastPathComponent : @"";
    NSArray *blob = gBlobs[token];
    BezelPane *pane = [gApp paneSerial:serial];
    if (!pane || !blob || [blob[0] unsignedIntValue] != serial)
        return bezel_ipc_error(BZ_GONE);
    [gBlobs removeObjectForKey:token];
    pane->noFetch = YES;
    if ([blob[2] boolValue]) return bezel_ipc_error(BZ_NO_BYTES);
    return BZDup([[NSString alloc] initWithData:blob[1]
                                       encoding:NSUTF8StringEncoding])
               ?: bezel_ipc_error(BZ_GONE);
}

/* A window that is gone, or has a new page, will not fetch these. */
static void BZDropBlobs(uint32_t serial)
{
    for (NSString *token in gBlobs.allKeys)
        if ([gBlobs[token][0] unsignedIntValue] == serial)
            [gBlobs removeObjectForKey:token];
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
    BOOL _hidden;   /* the options ask for a window that starts hidden */
    NSMutableArray<BezelPane *> *_panes;
    uint32_t _serial;
    WKWebsiteDataStore *_store; /* headless: one store for every window */
}

- (instancetype)initWithConfig:(const BezelWindowConfig *)cfg
                         entry:(NSURL *)entry
                          eval:(NSString *)eval
                    screenshot:(NSString *)screenshot
                    autoExitMs:(int)autoExitMs
{
    if ((self = [super init])) {
        _cfg = *cfg;
        _panes = [NSMutableArray array];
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
    if (_revealed && !_hidden && !NSApp.active) [self showMainWindow:nil];
}

- (void)start
{
    if (_started) return;
    _started = YES;
    if (!_headless && NSApp.activationPolicy != BZPolicy(NO))
        [NSApp setActivationPolicy:BZPolicy(NO)];
    /* Read now, because the app's start handler may have set them. */
    NSDictionary *o = gMainOptions;
    if (BZNum(o, @"width")) _cfg.width = BZNum(o, @"width").intValue;
    if (BZNum(o, @"height")) _cfg.height = BZNum(o, @"height").intValue;
    if (BZNum(o, @"minWidth")) _cfg.min_w = BZNum(o, @"minWidth").intValue;
    if (BZNum(o, @"minHeight")) _cfg.min_h = BZNum(o, @"minHeight").intValue;
    _cfg.resizable = BZFlag(o, @"resizable", _cfg.resizable != 0);
    _cfg.frameless = BZFlag(o, @"frameless", _cfg.frameless != 0);
    _cfg.transparent = BZFlag(o, @"transparent", _cfg.transparent != 0);
    _cfg.vibrancy = BZWantsMaterial(o, _cfg.vibrancy != 0);
    _hidden = !BZFlag(o, @"visible", YES);
    [self buildWindow];
    [self buildWebView];
    [_webView loadRequest:[NSURLRequest requestWithURL:_entry]];
    if (!_headless || gMenuItems.count || gMenuOptions) [self buildMenu];
    if (gTray) gApplyTray();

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
    BZStopInstanceListener();
    if (_sessionEnds) { /* AppKit waits for this answer, then calls exit() */
        _sessionEnds = NO;
        [NSApp replyToApplicationShouldTerminate:YES];
        return;
    }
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
    BZStopInstanceListener();
    for (BezelPane *pane in _panes.copy) {
        [self forget:pane];
        [pane.window orderOut:nil];
        [pane.window close];
    }
    if (gStatusItem) {
        [[NSStatusBar systemStatusBar] removeStatusItem:gStatusItem];
        gStatusItem = nil;
    }
    gTrayMenu = nil; /* its items point at this run */
    [gBlobs removeAllObjects];
    _webView = nil;
    _window = nil;
}

/* Cmd+Q and the Dock's Quit end bezel_run instead of calling exit(), so the
 * host program gets to clean up. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app
{
    /* "Cancel" would also cancel a logout, restart or shutdown. */
    BOOL session = [NSAppleEventManager.sharedAppleEventManager.currentAppleEvent
                       attributeDescriptorForKeyword:kAEQuitReason] != nil;
    BezelPane *main = [self paneNamed:@"main"];
    if (main) {
        if ([self notify:main event:@"quit-requested"
                  detail:@{ @"session" : session ? @YES : @NO } page:NO]) {
            if (!session) return NSTerminateCancel;
            if (_stopping) return NSTerminateNow; /* it has quit already */
            /* The app sees to its things and then calls bezel_quit. */
            _sessionEnds = YES;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                                         BEZEL_SESSION_WAIT * NSEC_PER_SEC),
                           dispatch_get_main_queue(), ^{
                if (!self->_sessionEnds) return;
                self->_sessionEnds = NO;
                [NSApp replyToApplicationShouldTerminate:NO];
            });
            return NSTerminateLater;
        }
        if (main->closeGuard) {
            [self notify:main event:@"close-requested" detail:@{} page:YES];
            return NSTerminateCancel;
        }
    }
    if (session) return NSTerminateNow; /* AppKit calls exit(); atexit handlers still run */
    [self stopWithCode:BEZEL_EXIT_OK];
    return NSTerminateCancel;
}

/* A click on the Dock icon brings a hidden main window back. */
- (BOOL)applicationShouldHandleReopen:(NSApplication *)app
                    hasVisibleWindows:(BOOL)visible
{
    BezelPane *main = [self paneNamed:@"main"];
    if (main && [self notify:main event:@"reopen"
                      detail:@{ @"visible" : visible ? @YES : @NO }
                        page:(bezel__g.caps & BEZEL_CAP_WINDOW_CONTROL) != 0])
        return NO; /* native code has seen to it */
    if (!visible && _loaded && !_window.miniaturized) [self showMainWindow:nil];
    return YES;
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
    BezelPane *pane = [self paneForWindow:note.object];
    BOOL main = pane.window == _window;
    if (!pane || pane->closed) return; /* a handler may close it again */
    pane->closed = YES;
    if (!main) [self forget:pane]; /* first, so a handler can reuse the label */
    [self notify:pane event:@"closed" detail:@{} page:NO];
    if (main) [self stopWithCode:BEZEL_EXIT_OK];
}

/* ---- panes ------------------------------------------------------------- */

- (NSArray<BezelPane *> *)panes
{
    return _panes.copy;
}

- (BezelPane *)paneNamed:(NSString *)label
{
    for (BezelPane *p in _panes)
        if ([p.label isEqualToString:label]) return p;
    return nil;
}

- (BezelPane *)paneSerial:(uint32_t)serial
{
    for (BezelPane *p in _panes)
        if (p.serial == serial) return p;
    return nil;
}

- (BezelPane *)paneForWindow:(id)window
{
    for (BezelPane *p in _panes)
        if (p.window == window) return p;
    return nil;
}

- (BezelPane *)paneForWebView:(id)webView
{
    for (BezelPane *p in _panes)
        if (p.webView == webView) return p;
    return nil;
}

- (BezelPane *)addPane:(NSString *)label window:(NSWindow *)window
               options:(NSDictionary *)options
{
    BezelPane *p = [BezelPane new];
    p.label = label;
    /* A ticket holds 16 bits of it (bezel_ipc_defer). */
    do _serial = _serial % 0xFFFF + 1;
    while ([self paneSerial:_serial]);
    p.serial = _serial;
    p.window = window;
    p.options = options;
    p->closeGuard = BZFlag(options, @"closeGuard", NO);
    p->visible = BZFlag(options, @"visible", YES);
    p->onTop = BZFlag(options, @"alwaysOnTop", NO);
    /* The main window leads the list, also when a start handler was first. */
    [_panes insertObject:p atIndex:[label isEqualToString:@"main"] ? 0
                                                                 : _panes.count];
    [window addObserver:self forKeyPath:@"effectiveAppearance" options:0
                context:NULL];
    return p;
}

/* Lets go of a window that is closing, or about to. */
- (void)forget:(BezelPane *)pane
{
    if (![_panes containsObject:pane]) return;
    [pane.window removeObserver:self forKeyPath:@"effectiveAppearance"];
    [self watchButtons:pane on:NO];
    [pane.webView.configuration.userContentController
        removeScriptMessageHandlerForName:@"bezel"];
    [pane.webView stopLoading];
    pane.webView.navigationDelegate = nil;
    pane.webView.UIDelegate = nil;
    pane.window.delegate = nil;
    [_panes removeObject:pane];
    BZDropBlobs(pane.serial);
    /* a window may be closing from inside its own page's call */
    dispatch_async(dispatch_get_main_queue(), ^{ (void)pane.webView; });
}

/* ---- events ------------------------------------------------------------ */

- (BOOL)notify:(BezelPane *)pane event:(NSString *)event
        detail:(NSDictionary *)detail page:(BOOL)page
{
    NSString *json = BZJSON(detail);
    BOOL refused = gWindowHandler &&
                   gWindowHandler(pane.label.UTF8String, event.UTF8String,
                                  json.UTF8String, gWindowCtx) != 0;
    if (page && !refused && !_stopping) {
        char *js = bezel__event_js(
            [@"bezel:" stringByAppendingString:event].UTF8String,
            json.UTF8String);
        if (js)
            [pane.webView evaluateJavaScript:BZStr(js) completionHandler:nil];
        bezel_free(js);
    }
    return refused;
}

/* Window events reach a page that may control its window. */
- (void)windowEvent:(NSString *)event of:(id)window detail:(NSDictionary *)detail
{
    BezelPane *p = [self paneForWindow:window];
    if (!p || _stopping) return;
    [self notify:p event:event detail:detail
            page:(bezel__caps_for(p.label.UTF8String) &
                  BEZEL_CAP_WINDOW_CONTROL) != 0];
}

- (void)syncChrome:(BezelPane *)p
{
    if (!p || !p.webView) return;
    NSDictionary *c = BZChromeDict(p.window, p.options, p->fullscreen);
    [p.webView evaluateJavaScript:BZChromeApplyJS(c) completionHandler:nil];
}

- (void)placeButtons:(id)window
{
    BezelPane *p = [self paneForWindow:window];
    if (!p) return;
    if (!_headless) BZPlaceButtons(p.window, p.options);
    [self syncChrome:p];
}

/* AppKit moved the title bar or a button of one of the windows. Put them back
 * before the next drawing, and once more when AppKit has finished: it moves one
 * view at a time. The flag keeps our own moves from calling in again. */
- (void)buttonsMoved:(NSNotification *)note
{
    static BOOL moving;
    NSWindow *w = [note.object window];
    if (moving || !w) return;
    moving = YES;
    [self placeButtons:w];
    moving = NO;
    __weak BezelApp *weak = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        moving = YES;
        [weak placeButtons:w];
        moving = NO;
    });
}

- (void)watchButtons:(BezelPane *)p on:(BOOL)on
{
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    BOOL pos = p.options[@"trafficLightPosition"] != nil;
    BOOL dim = BZFlag(p.options, @"trafficLightsDimmed", NO);
    if (_headless || (!pos && !dim)) return;
    if (on && pos) (void)BZButtonStep(p.window);
    for (NSUInteger kind = NSWindowCloseButton; kind <= NSWindowZoomButton + 1; kind++) {
        NSView *view = kind <= NSWindowZoomButton
            ? [p.window standardWindowButton:kind]
            : [p.window standardWindowButton:NSWindowCloseButton].superview.superview;
        if (!view) continue;
        [center removeObserver:self name:NSViewFrameDidChangeNotification
                        object:view];
        if (!on) continue;
        view.postsFrameChangedNotifications = YES;
        [center addObserver:self selector:@selector(buttonsMoved:)
                       name:NSViewFrameDidChangeNotification object:view];
    }
    if (on) [self placeButtons:p.window];
    else BZSyncDimButtons(p.window, @{});
}

- (void)windowDidBecomeKey:(NSNotification *)note
{
    [self placeButtons:note.object];
    [self windowEvent:@"focus" of:note.object detail:@{}];
}

- (void)windowDidResignKey:(NSNotification *)note
{
    [self placeButtons:note.object];
    [self windowEvent:@"blur" of:note.object detail:@{}];
}

- (void)windowDidMove:(NSNotification *)note
{
    BezelPane *p = [self paneForWindow:note.object];
    if (!p) return;
    NSRect r = [self topLeft:p.window.frame];
    [self windowEvent:@"move" of:note.object
               detail:@{ @"x" : @(r.origin.x), @"y" : @(r.origin.y) }];
}

- (void)windowDidResize:(NSNotification *)note
{
    BezelPane *p = [self paneForWindow:note.object];
    if (!p) return;
    NSSize size = [p.window contentRectForFrameRect:p.window.frame].size;
    [self placeButtons:note.object];
    [self windowEvent:@"resize" of:note.object
               detail:@{ @"width" : @(size.width), @"height" : @(size.height) }];
}

- (void)windowWillEnterFullScreen:(NSNotification *)note
{
    BZSyncDimButtons(note.object, @{});
}

- (void)windowDidEnterFullScreen:(NSNotification *)note
{
    BezelPane *p = [self paneForWindow:note.object];
    if (p) p->fullscreen = YES;
    [self placeButtons:note.object];
}

- (void)windowDidExitFullScreen:(NSNotification *)note
{
    BezelPane *p = [self paneForWindow:note.object];
    if (p) p->fullscreen = NO;
    [self placeButtons:note.object];
}

- (NSString *)themeOf:(NSWindow *)window
{
    return [[window.effectiveAppearance
               bestMatchFromAppearancesWithNames:@[
                   NSAppearanceNameAqua, NSAppearanceNameDarkAqua
               ]] isEqualToString:NSAppearanceNameDarkAqua]
               ? @"dark"
               : @"light";
}

- (void)observeValueForKeyPath:(NSString *)keyPath ofObject:(id)object
                        change:(NSDictionary *)change context:(void *)context
{
    [self placeButtons:object];
    [self windowEvent:@"theme" of:object
               detail:@{ @"theme" : [self themeOf:object] }];
}

/* Asked by the close button, Cmd+W and the "close" operation. */
- (BOOL)mayClose:(BezelPane *)pane
{
    if ([self notify:pane event:@"close-requested" detail:@{}
                page:pane->closeGuard])
        return NO;
    return !pane->closeGuard;
}

- (BOOL)windowShouldClose:(NSWindow *)sender
{
    BezelPane *p = [self paneForWindow:sender];
    return p ? [self mayClose:p] : YES;
}

- (void)menuChosen:(NSMenuItem *)item
{
    NSEvent *e = NSApp.currentEvent;
    BezelPane *p = [self paneForWindow:NSApp.keyWindow] ?: [self paneNamed:@"main"];
    /* a held shortcut must not fire again and again */
    if (e.type == NSEventTypeKeyDown && e.isARepeat) return;
    if (p)
        [self notify:p event:@"menu" detail:@{ @"id" : item.representedObject }
                page:YES];
}

- (void)trayChosen:(NSMenuItem *)item
{
    BezelPane *p = [self paneNamed:@"main"];
    if (p)
        [self notify:p event:@"menu"
              detail:@{ @"id" : item.representedObject, @"tray" : @YES }
                page:YES];
}

/* A click on the tray item: tells the app, and says whether the menu opens. */
- (BOOL)trayClick:(NSString *)button
{
    BezelPane *p = [self paneNamed:@"main"];
    if (p)
        [self notify:p event:@"tray-click" detail:@{ @"button" : button }
                page:YES];
    return gTrayMenu && ([button isEqualToString:@"right"] ||
                         BZFlag(gTray, @"menuOnLeftClick", YES));
}

- (void)trayClicked:(id)sender
{
    NSEvent *e = NSApp.currentEvent;
    BOOL right = e.type == NSEventTypeRightMouseDown ||
                 (e.type == NSEventTypeLeftMouseDown &&
                  (e.modifierFlags & NSEventModifierFlagControl));
    if (![self trayClick:right ? @"right" : @"left"]) return;
    /* Attached only while open, so that a click reaches us the next time. */
    gStatusItem.menu = gTrayMenu;
    [gStatusItem.button performClick:nil];
    gStatusItem.menu = nil;
}

- (void)deliverInstances
{
    BezelPane *p = [self paneNamed:@"main"];
    if (!_loaded || !p) return;
    for (NSString *json in gInstances.copy) {
        NSDictionary *detail = BZParse(json.UTF8String);
        [gInstances removeObject:json];
        if (![detail isKindOfClass:NSDictionary.class]) continue;
        if (!_headless) {
            if (p.window.miniaturized) [p.window deminiaturize:nil];
            [self showMainWindow:nil];
        }
        [self notify:p event:@"second-instance" detail:detail
                page:(bezel__g.caps & BEZEL_CAP_EVENTS) != 0];
    }
}

/* ---- window operations ------------------------------------------------- */

/* Global coordinates with the origin at the top left of the primary screen. */
- (NSRect)topLeft:(NSRect)r
{
    r.origin.y = NSMaxY(NSScreen.screens.firstObject.frame) - NSMaxY(r);
    return r;
}

- (NSDictionary *)rect:(NSRect)r
{
    return @{ @"x" : @(r.origin.x), @"y" : @(r.origin.y),
              @"width" : @(r.size.width), @"height" : @(r.size.height) };
}

- (NSDictionary *)monitor:(NSScreen *)screen
{
    if (!screen) return nil;
    NSMutableDictionary *m =
        [[self rect:[self topLeft:screen.frame]] mutableCopy];
    m[@"name"] = screen.localizedName ?: @"";
    m[@"workArea"] = [self rect:[self topLeft:screen.visibleFrame]];
    m[@"scaleFactor"] = @(screen.backingScaleFactor);
    m[@"primary"] = @((BOOL)(screen == NSScreen.screens.firstObject));
    return m;
}

- (NSDictionary *)stateOf:(BezelPane *)p
{
    NSWindow *w = p.window;
    NSRect outer = [self topLeft:w.frame];
    NSSize inner = [w contentRectForFrameRect:w.frame].size;
    BOOL overlay = !_headless &&
                   (w.styleMask & NSWindowStyleMaskFullSizeContentView);
    NSMutableDictionary *d = [@{
        @"label" : p.label,
        @"title" : w.title ?: @"",
        @"url" : p.webView.URL.absoluteString ?: @"",
        @"x" : @(outer.origin.x),
        @"y" : @(outer.origin.y),
        @"width" : @(inner.width),
        @"height" : @(inner.height),
        @"outerWidth" : @(outer.size.width),
        @"outerHeight" : @(outer.size.height),
        @"scaleFactor" : @(w.backingScaleFactor),
        @"visible" : @(p->visible),
        @"focused" : @(w.isKeyWindow),
        @"minimized" : @((BOOL)(_headless ? p->minimized : w.isMiniaturized)),
        @"maximized" : @((BOOL)(_headless || !(w.styleMask & NSWindowStyleMaskTitled)
                                    ? p->maximized : w.isZoomed)),
        @"fullscreen" : @(p->fullscreen),
        @"alwaysOnTop" : @(p->onTop),
        @"level" : @(w.level),
        @"vibrancy" : @((BOOL)(p.effect != nil)),
        @"closeGuard" : @(p->closeGuard),
        @"theme" : [self themeOf:w],
        @"titleBarInset" : @(overlay ? NSHeight(w.frame) -
                                           NSHeight(w.contentLayoutRect) : 0),
    } mutableCopy];
    d[@"monitor"] = [self monitor:w.screen ?: NSScreen.screens.firstObject];
    if (p.effect) d[@"material"] = p.material;
    NSDictionary *chrome = BZChromeDict(w, p.options, p->fullscreen);
    d[@"chrome"] = chrome;
    NSButton *close = [w standardWindowButton:NSWindowCloseButton];
    if (close && !close.hidden) { /* where they are, from the top left */
        NSRect r = [close convertRect:close.bounds toView:nil];
        d[@"windowButtons"] = @{
            @"x" : @(NSMinX(r)),
            @"y" : @(NSHeight(w.frame) - NSMaxY(r)),
            @"width" : chrome[@"width"],
            @"right" : chrome[@"right"],
            @"bottom" : chrome[@"bottom"],
            @"safeLeft" : chrome[@"safeLeft"],
            @"safeTop" : chrome[@"safeTop"],
            @"visible" : chrome[@"visible"],
            @"barHeight" : @(NSHeight(close.superview.superview.frame)),
            @"height" : @(NSHeight(close.frame)) };
    }
    return d;
}

- (void)setVibrancy:(BOOL)on pane:(BezelPane *)p
{
    /* what was last chosen, else what the options say */
    if (!p.material)
        p.material = BZText(p.options, @"vibrancy") ?: @"underWindowBackground";
    if (!p.materialState)
        p.materialState = BZText(p.options, @"vibrancyState") ?: @"followsWindow";
    BOOL clear = BZFlag(p.options, @"transparent",
                        [p.label isEqualToString:@"main"] && _cfg.transparent);
    NSView *root = p.window.contentView;
    if (on && !p.effect) {
        NSVisualEffectView *fx =
            [[NSVisualEffectView alloc] initWithFrame:root.bounds];
        fx.blendingMode = NSVisualEffectBlendingModeBehindWindow;
        fx.material = BZMaterial(p.material).integerValue;
        fx.state = BZMaterialState(p.materialState).integerValue;
        fx.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [root addSubview:fx positioned:NSWindowBelow relativeTo:nil];
        p.effect = fx;
    } else if (!on && p.effect) {
        [p.effect removeFromSuperview];
        p.effect = nil;
    } else {
        p.effect.material = BZMaterial(p.material).integerValue;
        p.effect.state = BZMaterialState(p.materialState).integerValue;
        return;
    }
    p.window.opaque = !(on || clear);
    p.window.backgroundColor =
        clear ? NSColor.clearColor : NSColor.windowBackgroundColor;
    [p.webView setValue:@(!(on || clear)) forKey:@"drawsBackground"];
}

/* The parts of the options that are the same for every window, applied once
 * the window exists and before it is shown. */
- (void)dress:(NSWindow *)w options:(NSDictionary *)o
{
    NSString *theme = BZText(o, @"theme");
    if (BZText(o, @"title")) w.title = BZText(o, @"title");
    if (theme)
        w.appearance = [NSAppearance
            appearanceNamed:[theme isEqualToString:@"dark"]
                                ? NSAppearanceNameDarkAqua
                                : NSAppearanceNameAqua];
    if (_headless) return;
    if ([BZText(o, @"titleBar") isEqualToString:@"overlay"]) {
        w.styleMask |= NSWindowStyleMaskFullSizeContentView;
        w.titlebarAppearsTransparent = YES;
        w.titleVisibility = NSWindowTitleHidden;
    }
    if (!BZFlag(o, @"trafficLights", YES)) {
        [w standardWindowButton:NSWindowCloseButton].hidden = YES;
        [w standardWindowButton:NSWindowMiniaturizeButton].hidden = YES;
        [w standardWindowButton:NSWindowZoomButton].hidden = YES;
    }
    if (!BZFlag(o, @"shadow", YES)) w.hasShadow = NO;
    if (BZFlag(o, @"alwaysOnTop", NO)) w.level = NSFloatingWindowLevel;
    if (BZNum(o, @"level")) w.level = BZNum(o, @"level").integerValue;
}

- (void)move:(NSWindow *)w x:(double)x y:(double)y
{
    x = MAX(-1e6, MIN(1e6, x)); /* AppKit throws far outside this */
    y = MAX(-1e6, MIN(1e6, y));
    [w setFrameTopLeftPoint:
           NSMakePoint(x, NSMaxY(NSScreen.screens.firstObject.frame) - y)];
}

/* Where a new window goes: `x` and `y`, else with `center` the exact middle of
 * the primary screen's work area. NO leaves it to the caller: AppKit's own
 * center puts a window above the middle. */
- (BOOL)place:(NSWindow *)w options:(NSDictionary *)o
{
    if (BZNum(o, @"x") && BZNum(o, @"y")) {
        [self move:w x:BZNum(o, @"x").doubleValue y:BZNum(o, @"y").doubleValue];
        return YES;
    }
    NSScreen *screen = NSScreen.screens.firstObject;
    if (!screen || !BZFlag(o, @"center", NO)) return NO;
    NSRect area = [self topLeft:screen.visibleFrame];
    double scale = screen.backingScaleFactor ?: 1; /* on a whole pixel */
    [self move:w
             x:NSMinX(area) + floor((NSWidth(area) - NSWidth(w.frame)) * scale / 2) / scale
             y:NSMinY(area) + floor((NSHeight(area) - NSHeight(w.frame)) * scale / 2) / scale];
    return YES;
}

- (void)show:(BezelPane *)p focus:(BOOL)focus
{
    p->visible = YES;
    if (_headless) return;
    if (!focus) {
        [p.window orderFront:nil];
        [self placeButtons:p.window];
        return;
    }
    if (p.window == _window) {
        [self showMainWindow:nil];
        return;
    }
    [p.window makeKeyAndOrderFront:nil];
    [self placeButtons:p.window];
    [NSApp activateIgnoringOtherApps:YES];
}

- (NSString *)openPane:(NSString *)label options:(NSDictionary *)o
{
    NSURL *base = [NSURL
        URLWithString:[BZStr(bezel__origin()) stringByAppendingString:@"/"]];
    NSURL *url = [NSURL URLWithString:BZText(o, @"url") ?: @"index.html"
                        relativeToURL:base].absoluteURL;
    CGFloat width = BZNum(o, @"width").doubleValue ?: 800;
    CGFloat height = BZNum(o, @"height").doubleValue ?: 600;
    BOOL plain = BZFlag(o, @"borderless", NO) && !_headless;
    BOOL frameless = BZFlag(o, @"frameless", NO) && !plain;
    BOOL clear = BZFlag(o, @"transparent", NO);
    NSRect rect = NSMakeRect(0, 0, width, height);
    NSWindowStyleMask mask = NSWindowStyleMaskBorderless;

    if (!bezel__label_valid(label.UTF8String)) return @"bad window label";
    if ([self paneNamed:label] || [label isEqualToString:@"main"])
        return @"a window with this label is open";
    if (_panes.count >= 24) return @"too many windows";
    if (!url || !bezel__origin_trusted(url.absoluteString.UTF8String))
        return @"a window can only load the app's own pages";
    if (width < 1 || height < 1 || width > 16384 || height > 16384)
        return @"invalid window size";
    if (BZOptionProblem(o)) return BZOptionProblem(o);
    if (!_headless) {
        mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
               NSWindowStyleMaskMiniaturizable;
        if (BZFlag(o, @"resizable", YES)) mask |= NSWindowStyleMaskResizable;
        if (frameless || plain) mask |= NSWindowStyleMaskFullSizeContentView;
        if (plain) mask &= ~(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable);
    }
    NSWindow *w = [[plain ? BezelPlainWindow.class : NSWindow.class alloc]
        initWithContentRect:rect styleMask:mask
                    backing:NSBackingStoreBuffered defer:NO];
    w.releasedWhenClosed = NO;
    w.title = _appName;
    w.delegate = self;
    if (!_headless && !plain && BZFlag(o, @"resizable", YES))
        w.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    w.contentMinSize =
        NSMakeSize(MIN(MAX(BZNum(o, @"minWidth").doubleValue, 1), 16384),
                   MIN(MAX(BZNum(o, @"minHeight").doubleValue, 1), 16384));
    if (frameless && !_headless) {
        w.titlebarAppearsTransparent = YES;
        w.titleVisibility = NSWindowTitleHidden;
        [w standardWindowButton:NSWindowCloseButton].hidden = YES;
        [w standardWindowButton:NSWindowMiniaturizeButton].hidden = YES;
        [w standardWindowButton:NSWindowZoomButton].hidden = YES;
    }
    if (clear) {
        w.opaque = NO;
        w.backgroundColor = NSColor.clearColor;
    }
    BezelPane *p = [self addPane:label window:w options:o];
    [self dress:w options:o];
    if (![self place:w options:o]) [w center];
    p.webView = [self newWebView:w.contentView.bounds label:label options:o];
    [self mount:p.webView in:w.contentView top:w.contentView.topAnchor];
    if (clear) [p.webView setValue:@NO forKey:@"drawsBackground"];
    if (BZWantsMaterial(o, NO)) [self setVibrancy:YES pane:p];
    [self watchButtons:p on:YES];
    p.url = url;
    [p.webView loadRequest:[NSURLRequest requestWithURL:url]];
    if (_headless)
        [self configureHeadlessWindow:w];
    else if (BZFlag(o, @"visible", YES)) {
        [self show:p focus:BZFlag(o, @"focus", YES)];
        [w makeFirstResponder:p.webView];
    }
    return nil;
}

- (char *)windowOp:(NSString *)op label:(NSString *)label args:(NSDictionary *)args
{
    if ([op isEqualToString:@"open"]) {
        NSString *problem = [self openPane:label options:args];
        return problem ? bezel_ipc_error(problem.UTF8String) : NULL;
    }
    if ([op isEqualToString:@"list"]) {
        NSMutableArray *all = [NSMutableArray array];
        for (BezelPane *p in _panes) [all addObject:p.label];
        return BZDup(BZJSON(all));
    }
    if ([op isEqualToString:@"monitors"]) {
        NSMutableArray *all = [NSMutableArray array];
        NSScreen *here = [self paneNamed:label].window.screen;
        for (NSScreen *screen in NSScreen.screens) {
            NSMutableDictionary *m = [[self monitor:screen] mutableCopy];
            m[@"current"] = @((BOOL)(screen == here));
            [all addObject:m];
        }
        return BZDup(BZJSON(all));
    }

    BezelPane *p = [self paneNamed:label];
    NSWindow *w = p.window;
    double x = BZNum(args, @"x").doubleValue, y = BZNum(args, @"y").doubleValue;
    double width = BZNum(args, @"width").doubleValue;
    double height = BZNum(args, @"height").doubleValue;
    BOOL value = BZFlag(args, @"value", YES);
    if (!p) return bezel_ipc_error("no window with this label");

    if ([op isEqualToString:@"state"]) return BZDup(BZJSON([self stateOf:p]));
    if ([op isEqualToString:@"setTitle"]) {
        if (!BZText(args, @"title"))
            return bezel_ipc_error("expected {title: string}");
        w.title = BZText(args, @"title");
        [self placeButtons:w];
    } else if ([op isEqualToString:@"show"]) {
        [self show:p focus:BZFlag(args, @"focus", NO)];
    } else if ([op isEqualToString:@"hide"]) {
        p->visible = NO;
        if (!_headless) [w orderOut:nil];
    } else if ([op isEqualToString:@"focus"]) {
        [self show:p focus:YES];
    } else if ([op isEqualToString:@"close"]) {
        if ([self mayClose:p]) [w close];
    } else if ([op isEqualToString:@"destroy"]) {
        [w close];
    } else if ([op isEqualToString:@"minimize"] ||
               [op isEqualToString:@"unminimize"]) {
        p->minimized = [op isEqualToString:@"minimize"];
        if (!_headless) {
            if (p->minimized) [w miniaturize:nil];
            else [w deminiaturize:nil];
        }
    } else if ([op isEqualToString:@"maximize"] ||
               [op isEqualToString:@"unmaximize"] ||
               [op isEqualToString:@"toggleMaximize"]) {
        BOOL plain = _headless || !(w.styleMask & NSWindowStyleMaskTitled);
        BOOL now = plain ? p->maximized : w.isZoomed;
        BOOL want = [op isEqualToString:@"toggleMaximize"]
                        ? !now : [op isEqualToString:@"maximize"];
        if (want == now) return NULL;
        if (!plain) {
            [w zoom:nil];
        } else {
            if (want) p->restore = w.frame;
            p->maximized = want;
            [w setFrame:want ? (w.screen ?: NSScreen.screens.firstObject).visibleFrame
                             : p->restore
                display:YES];
        }
    } else if ([op isEqualToString:@"setFullscreen"]) {
        if (_headless) {
            p->fullscreen = value;
        } else if (value != p->fullscreen) {
            w.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
            [w toggleFullScreen:nil];
        }
    } else if ([op isEqualToString:@"setSize"] ||
               [op isEqualToString:@"setMinSize"]) {
        if (width < 1 || height < 1 || width > 16384 || height > 16384)
            return bezel_ipc_error("expected {width, height}");
        if ([op isEqualToString:@"setMinSize"]) {
            w.contentMinSize = NSMakeSize(width, height);
        } else {
            NSRect f = [w frameRectForContentRect:NSMakeRect(0, 0, width, height)];
            f.origin = NSMakePoint(w.frame.origin.x, NSMaxY(w.frame) - f.size.height);
            [w setFrame:f display:YES];
        }
    } else if ([op isEqualToString:@"setPosition"]) {
        if (!BZNum(args, @"x") || !BZNum(args, @"y"))
            return bezel_ipc_error("expected {x, y}");
        [self move:w x:x y:y];
    } else if ([op isEqualToString:@"center"]) {
        if (![self place:w options:@{ @"center" : @YES }]) [w center];
    } else if ([op isEqualToString:@"setAlwaysOnTop"]) {
        p->onTop = value;
        if (!_headless)
            w.level = value ? NSFloatingWindowLevel : NSNormalWindowLevel;
    } else if ([op isEqualToString:@"setTheme"]) {
        NSString *theme = BZText(args, @"value");
        w.appearance = !theme ? nil : [NSAppearance appearanceNamed:
            [theme isEqualToString:@"dark"] ? NSAppearanceNameDarkAqua
                                            : NSAppearanceNameAqua];
    } else if ([op isEqualToString:@"setVibrancy"]) {
        NSString *material = BZText(args, @"value");
        NSString *state = BZText(args, @"state");
        if (material && !BZMaterial(material))
            return bezel_ipc_error("unknown window material");
        if (state && !BZMaterialState(state))
            return bezel_ipc_error("state is followsWindow, active or inactive");
        if (material) p.material = material;
        if (state) p.materialState = state;
        [self setVibrancy:material ? YES : value pane:p];
    } else if ([op isEqualToString:@"setCloseGuard"]) {
        p->closeGuard = value;
    } else if ([op isEqualToString:@"startDragging"]) {
        /* The press reached the page first, so hand AppKit a fresh one. */
        if (!_headless && (NSEvent.pressedMouseButtons & 1))
            [w performWindowDragWithEvent:[NSEvent
                mouseEventWithType:NSEventTypeLeftMouseDown
                          location:w.mouseLocationOutsideOfEventStream
                     modifierFlags:0
                         timestamp:NSProcessInfo.processInfo.systemUptime
                      windowNumber:w.windowNumber
                           context:nil
                       eventNumber:0
                        clickCount:1
                          pressure:1]];
    } else {
        return bezel_ipc_error("unknown window operation");
    }
    return NULL;
}

- (void)showMainWindow:(id)sender
{
    if (_headless) return;
    _revealed = YES;
    BezelPane *main = [self paneNamed:@"main"];
    if (main) main->visible = YES;
    [_window makeKeyAndOrderFront:nil];
    [self placeButtons:_window];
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
    if (!_revealed && !_stopping && !_hidden) [self showMainWindow:nil];
}

/* Shows the window before there is a web view, if it can look right. */
- (void)showEarly
{
    unsigned char rgb[3];
    if (_hidden) return;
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
    NSMenu *view = [[NSMenu alloc] initWithTitle:@"View"];
    NSMenu *win = [[NSMenu alloc] initWithTitle:@"Window"];
    NSMenu *services = [[NSMenu alloc] initWithTitle:@"Services"];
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
    NSInteger appInsert = app.numberOfItems;
    BOOL appCustom = NO;
    item = BZItem(app, @"Services", NULL, @"");
    item.submenu = services;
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

    if (_cfg.devtools) {
        BZItem(view, @"Reload", @selector(reloadPage:), @"r").target = self;
        [view addItem:[NSMenuItem separatorItem]];
    }
    item = BZItem(view, @"Enter Full Screen", @selector(toggleFullScreen:), @"f");
    item.keyEquivalentModifierMask =
        NSEventModifierFlagCommand | NSEventModifierFlagControl;

    BZItem(win, @"Minimize", @selector(performMiniaturize:), @"m");
    BZItem(win, @"Zoom", @selector(performZoom:), @"");
    if (BZFlag(gMenuOptions, @"windowClose", YES))
        BZItem(win, @"Close", @selector(performClose:), @"w");
    [win addItem:[NSMenuItem separatorItem]];
    BZItem(win, @"Bring All to Front", @selector(arrangeInFront:), @"");

    NSMutableDictionary<NSString *, NSMenu *> *menus =
        [@{ @"App" : app, @"Edit" : edit, @"View" : view, @"Window" : win }
            mutableCopy];
    NSMutableArray<NSString *> *extras = [NSMutableArray array];
    for (NSArray *spec in gMenuItems) {
        NSString *title = spec[0];
        NSMenu *menu = menus[title];
        if (!menu) {
            menu = [[NSMenu alloc] initWithTitle:title];
            menus[title] = menu;
            if (![title isEqualToString:@"File"] &&
                ![title isEqualToString:@"Help"])
                [extras addObject:title];
        }
        item = [[NSMenuItem alloc] initWithTitle:spec[2]
                                          action:@selector(menuChosen:)
                                   keyEquivalent:spec[3]];
        item.keyEquivalentModifierMask = [spec[4] unsignedIntegerValue];
        item.representedObject = spec[1];
        item.target = self;
        if (menu == app) {
            /* Custom application items sit between About and Services. */
            if (!appCustom) {
                [app insertItem:[NSMenuItem separatorItem] atIndex:appInsert];
                appCustom = YES;
            }
            [app insertItem:item atIndex:appInsert++];
        } else {
            [menu addItem:item];
        }
    }

    NSMutableArray<NSString *> *order = [NSMutableArray array];
    NSArray *wanted = [gMenuOptions[@"order"] isKindOfClass:NSArray.class]
                          ? gMenuOptions[@"order"] : nil;
    if (wanted) {
        for (NSString *t in wanted)
            if (menus[t] && ![t isEqualToString:@"App"] &&
                ![order containsObject:t])
                [order addObject:t];
    }
    NSMutableArray<NSString *> *fallback = [NSMutableArray array];
    if (menus[@"File"]) [fallback addObject:@"File"];
    [fallback addObjectsFromArray:@[ @"Edit", @"View" ]];
    [fallback addObjectsFromArray:extras];
    [fallback addObject:@"Window"];
    if (menus[@"Help"]) [fallback addObject:@"Help"];
    for (NSString *t in fallback) {
        if ([order containsObject:t]) continue;
        if ([t isEqualToString:@"Help"]) {
            [order addObject:t];
        } else {
            NSUInteger winIdx = [order indexOfObject:@"Window"];
            if (winIdx != NSNotFound) [order insertObject:t atIndex:winIdx];
            else [order addObject:t];
        }
    }

    [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""].submenu = app;
    for (NSString *t in order)
        [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""].submenu = menus[t];
    NSApp.mainMenu = bar;
    NSApp.servicesMenu = services;
    NSApp.windowsMenu = win;
    NSApp.helpMenu = menus[@"Help"];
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
    if (!_headless && _cfg.resizable)
        _window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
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

    _window.contentView = [[NSView alloc] initWithFrame:rect];
    BezelPane *pane = [self addPane:@"main" window:_window options:gMainOptions];
    if (_cfg.vibrancy && !_headless) [self setVibrancy:YES pane:pane];
    [self dress:_window options:gMainOptions];
    [self watchButtons:pane on:YES];
    if (vibrancy && !frameless &&
        ![BZText(gMainOptions, @"titleBar") isEqualToString:@"overlay"]) {
        /* The page sits below the title bar, so grow the window to keep the
         * configured size for the page itself. */
        CGFloat bar = NSHeight(_window.frame) -
                      NSHeight(_window.contentLayoutRect);
        if (bar > 0) [_window setContentSize:NSMakeSize(w, h + bar)];
    }
    BOOL placed = [self place:_window options:gMainOptions];
    if (_headless) {
        [self configureHeadlessWindow:_window];
    } else {
        if (!placed) [_window center];
        [self showEarly];
    }
}

- (WKWebView *)newWebView:(NSRect)frame label:(NSString *)label
                  options:(NSDictionary *)options
{
    WKWebViewConfiguration *conf = [WKWebViewConfiguration new];
    WKUserContentController *ucc = conf.userContentController;
    [conf setURLSchemeHandler:self forURLScheme:BZScheme()];
    /* The label is letters, digits, "-" and "_" (bezel__label_valid). */
    [ucc addUserScript:[[WKUserScript alloc]
          initWithSource:[NSString stringWithFormat:
                             @"window.__bezelWindow='%@';", label]
           injectionTime:WKUserScriptInjectionTimeAtDocumentStart
        forMainFrameOnly:YES]];
    [ucc addUserScript:[[WKUserScript alloc]
                             initWithSource:@(bezel__runtime_js)
                              injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                           forMainFrameOnly:YES]];
    if (bezel__g.diag)
        [ucc addUserScript:[[WKUserScript alloc]
                                 initWithSource:@(bezel__diag_js)
                                  injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                               forMainFrameOnly:YES]];
    NSDictionary *initChrome = BZChromeDict(_window, options, NO);
    [ucc addUserScript:[[WKUserScript alloc]
          initWithSource:BZChromeApplyJS(initChrome)
           injectionTime:WKUserScriptInjectionTimeAtDocumentStart
        forMainFrameOnly:YES]];
    if ([BZText(options, @"titleBar") isEqualToString:@"overlay"])
        [ucc addUserScript:[[WKUserScript alloc]
              initWithSource:@(kBZChromeCheckJS)
               injectionTime:WKUserScriptInjectionTimeAtDocumentStart
            forMainFrameOnly:YES]];
    if ([BZText(options, @"titleBar") isEqualToString:@"overlay"] ||
        BZFlag(options, @"frameless",
               [label isEqualToString:@"main"] && _cfg.frameless != 0))
        [ucc addUserScript:[[WKUserScript alloc]
              initWithSource:@"addEventListener('mousedown',function(e){"
                 "if(e.button!==0||!e.target||!e.target.closest)return;"
                 "if(e.target.closest('button,a,input,select,textarea,[role=button],[data-bezel-no-drag]'))return;"
                 "if(e.target.closest('[data-bezel-drag-region]'))"
                 "bezel.invoke('bezel.window.'+(e.detail===2?"
                 "'toggleMaximize':'startDragging')).catch(console.error)})"
               injectionTime:WKUserScriptInjectionTimeAtDocumentStart
            forMainFrameOnly:YES]];
    [ucc addScriptMessageHandler:self name:@"bezel"];
    if (_headless) { /* agent runs leave nothing behind on disk */
        if (!_store) _store = [WKWebsiteDataStore nonPersistentDataStore];
        conf.websiteDataStore = _store;
    }
    if (_cfg.devtools)
        [conf.preferences setValue:@YES forKey:@"developerExtrasEnabled"];

    Class kind = BZFlag(options, @"fileDrops", NO) ? BezelDropView.class
                                                   : WKWebView.class;
    WKWebView *view = [[kind alloc] initWithFrame:frame configuration:conf];
    view.navigationDelegate = self;
    view.UIDelegate = self;
    view.allowsLinkPreview = NO;
    if (@available(macOS 13.3, *)) view.inspectable = _cfg.devtools != 0;
    return view;
}

- (void)mount:(WKWebView *)view in:(NSView *)root top:(NSLayoutYAxisAnchor *)top
{
    view.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:view];
    [NSLayoutConstraint activateConstraints:@[
        [view.topAnchor constraintEqualToAnchor:top],
        [view.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [view.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [view.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
    ]];
}

- (void)buildWebView
{
    NSView *root = _window.contentView;
    BOOL vibrancy = _cfg.vibrancy && !_headless;
    _webView = [self newWebView:root.bounds label:@"main" options:gMainOptions];
    BezelPane *pane = [self paneNamed:@"main"];
    pane.webView = _webView;
    pane.url = _entry;
    if (_cfg.transparent || vibrancy || _backdrop)
        [_webView setValue:@NO forKey:@"drawsBackground"];
    /* With a unified title bar the page starts below it; frameless and
     * overlay pages get the whole window. */
    NSLayoutYAxisAnchor *top = root.topAnchor;
    if (vibrancy && !_cfg.frameless &&
        ![BZText(gMainOptions, @"titleBar") isEqualToString:@"overlay"])
        top = ((NSLayoutGuide *)_window.contentLayoutGuide).topAnchor;
    [self mount:_webView in:root top:top];
    /* AppKit picks this itself for a window shown after the page. */
    if (_revealed) [_window makeFirstResponder:_webView];
}

/* Headless windows are real, on-screen windows that are fully transparent,
 * click-through and behind everything else. WebKit then treats the page as
 * visible, so requestAnimationFrame, timers and CSS animations run exactly as
 * they do for a user. A window that is off-screen or never ordered in reports
 * document.visibilityState "hidden" and never fires requestAnimationFrame. */
- (void)configureHeadlessWindow:(NSWindow *)window
{
    window.alphaValue = 0;
    window.hasShadow = NO;
    window.ignoresMouseEvents = YES;
    window.excludedFromWindowsMenu = YES;
    window.collectionBehavior = NSWindowCollectionBehaviorTransient |
                                NSWindowCollectionBehaviorIgnoresCycle |
                                NSWindowCollectionBehaviorStationary;
    [window orderBack:nil];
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
    NSData *body = nil;
    NSMutableDictionary<NSString *, NSString *> *headers = [@{
        @"Cache-Control" : @"no-store",
        @"X-Content-Type-Options" : @"nosniff",
    } mutableCopy];

    NSString *waiting =
        [BZStr(bezel__origin()) stringByAppendingString:@"/__bezel/"];
    if ([url.absoluteString hasPrefix:waiting]) { /* a large value, once */
        NSString *token =
            [url.absoluteString substringFromIndex:waiting.length];
        NSArray *blob = gBlobs[token];
        status = 404;
        if (blob && [method isEqualToString:@"GET"] &&
            [blob[0] unsignedIntValue] == [self paneForWebView:webView].serial) {
            status = 200;
            body = blob[1];
            headers[@"Content-Type"] = [blob[2] boolValue]
                ? @"application/octet-stream" : @"application/json";
            [gBlobs removeObjectForKey:token];
        } else {
            body = [NSData data];
        }
    } else if (head || [method isEqualToString:@"GET"]) {
        status = bezel__resolve_url(url.absoluteString.UTF8String, &asset);
    }

    if (asset && status == 200) {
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
        /* On every asset: SVG and XML are pages too, and a worker follows the
         * policy that came with its script. */
        if (*bezel__csp()) {
            NSString *csp = BZStr(bezel__csp());
            if (csp) headers[@"Content-Security-Policy"] = csp;
        }
    } else if (!body) {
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
    BezelPane *pane = [self paneForWebView:message.webView];
    if (!text || !pane) return;
    const char *from = bezel__g.from;
    uint32_t serial = bezel__g.serial;
    bezel__g.from = pane.window == _window ? NULL : pane.label.UTF8String;
    bezel__g.serial = pane.serial;
    reply = bezel__dispatch(text);
    bezel__g.from = from;
    bezel__g.serial = serial;
    if (reply) {
        NSString *js = BZStr(reply);
        bezel_free(reply);
        if (js) [pane.webView evaluateJavaScript:js completionHandler:nil];
    }
}

/* ---- navigation -------------------------------------------------------- */

- (void)openExternally:(NSURL *)url
{
    NSString *scheme = url.scheme.lowercaseString;
    if (_headless) return;
    if ([scheme isEqualToString:@"https"] || [scheme isEqualToString:@"http"] ||
        [scheme isEqualToString:@"mailto"] || [scheme isEqualToString:@"tel"])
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

- (void)webView:(WKWebView *)webView didCommitNavigation:(WKNavigation *)nav
{
    BezelPane *p = [self paneForWebView:webView];
    if (!p) return;
    p->noFetch = NO;
    BZDropBlobs(p.serial);
}

- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)nav
{
    BezelPane *p = [self paneForWebView:webView];
    if (p) {
        [self syncChrome:p];
        if (!bezel__g.mirror && [BZText(p.options, @"titleBar") isEqualToString:@"overlay"]) {
            [webView evaluateJavaScript:
                @"new Promise(function(res){var d=0,f=function(){if(d)return;d=1;"
                "var c=window.__bezelCheckChrome?window.__bezelCheckChrome():null;"
                "res(c&&c.collisions?c.collisions.length:0);};requestAnimationFrame(f);setTimeout(f,120)})"
                      completionHandler:^(id val, NSError *err) {
                          if (!err && [val isKindOfClass:NSNumber.class] && [val integerValue] > 0)
                              fprintf(stderr, "bezel: traffic-light overlap detected (%ld) — reserve space with var(--bezel-safe-area-top) / var(--bezel-safe-area-left)\n",
                                      (long)[val integerValue]);
                      }];
        }
    }
    if (webView == _webView) [self firstLoadSettled:nil];
}

- (void)webView:(WKWebView *)webView
    didFailProvisionalNavigation:(WKNavigation *)nav
                       withError:(NSError *)error
{
    if (webView == _webView) [self firstLoadSettled:error];
}

- (void)webView:(WKWebView *)webView
    didFailNavigation:(WKNavigation *)nav
            withError:(NSError *)error
{
    if (webView == _webView) [self firstLoadSettled:error];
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
    [self deliverInstances];
    [self runTasks];
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)webView
{
    BezelPane *p = [self paneForWebView:webView];
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    fprintf(stderr, "bezel: the web content process exited unexpectedly\n");
    if (_tasksPending) {
        _failed = YES;
        [self stopWithCode:BEZEL_EXIT_FAILED];
        return;
    }
    if (!p) return;
    BZDropBlobs(p.serial);
    if (now - p->crashSince > 60) {
        p->crashSince = now;
        p->crashes = 0;
    }
    /* A page that dies on every load must not be reloaded for ever. */
    BOOL again = ++p->crashes <= 3;
    if (again) {
        if (webView.URL) [webView reload];
        else [webView loadRequest:[NSURLRequest requestWithURL:p.url]];
    } else {
        p->closeGuard = NO; /* a dead page could never let the app quit */
        fprintf(stderr, "bezel: it died 4 times in a minute; not reloading\n");
    }
    [self notify:p event:@"web-process-gone" detail:@{ @"recovered" : again ? @YES : @NO }
            page:NO];
}

/* ---- camera and microphone --------------------------------------------- */

- (void)webView:(WKWebView *)webView
    requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)o
                          initiatedByFrame:(WKFrameInfo *)frame
                                      type:(WKMediaCaptureType)type
                           decisionHandler:(void (^)(WKPermissionDecision))decide
    API_AVAILABLE(macos(12.0))
{
    uint32_t need = type == WKMediaCaptureTypeCamera ? BEZEL_MEDIA_CAMERA
                  : type == WKMediaCaptureTypeMicrophone
                      ? BEZEL_MEDIA_MICROPHONE
                      : BEZEL_MEDIA_CAMERA | BEZEL_MEDIA_MICROPHONE;
    NSString *origin = [NSString stringWithFormat:@"%@://%@", o.protocol, o.host];
    if (o.port) origin = [origin stringByAppendingFormat:@":%ld", (long)o.port];
    BOOL allowed = BZMediaAllowed(need, frame.isMainFrame, origin);
    /* allowed still means the system's own question; a headless run has
     * nobody to ask */
    decide(allowed && !_headless ? WKPermissionDecisionPrompt
                                 : WKPermissionDecisionDeny);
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
    [alert beginSheetModalForWindow:webView.window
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
    [alert beginSheetModalForWindow:webView.window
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
    [alert beginSheetModalForWindow:webView.window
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
    [panel beginSheetModalForWindow:webView.window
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

@implementation BezelDropView

- (NSArray<NSURL *> *)files:(id<NSDraggingInfo>)info
{
    return [info.draggingPasteboard
        readObjectsForClasses:@[ NSURL.class ]
                      options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
}

- (NSPoint)dragPoint:(id<NSDraggingInfo>)info
{
    NSPoint at = [self convertPoint:info.draggingLocation fromView:nil];
    return NSMakePoint(at.x, self.isFlipped ? at.y : self.bounds.size.height - at.y);
}

- (void)report:(NSString *)event info:(id<NSDraggingInfo>)info
         paths:(BOOL)includePaths
{
    NSMutableDictionary *detail = [NSMutableDictionary dictionary];
    for (BezelPane *p in gApp.panes) {
        if (p.webView != self) continue;
        if (info) {
            NSPoint at = [self dragPoint:info];
            if (includePaths)
                detail[@"paths"] = [[self files:info] valueForKey:@"path"] ?: @[];
            detail[@"x"] = @(at.x);
            detail[@"y"] = @(at.y);
        }
        [gApp notify:p event:event detail:detail page:YES];
    }
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
    if (![self files:info].count) return [super draggingEntered:info];
    _lastDragPos = [self dragPoint:info];
    _hasDragPos = YES;
    [self report:@"drag-enter" info:info paths:YES];
    return NSDragOperationCopy;
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info
{
    if (![self files:info].count) return [super draggingUpdated:info];
    NSPoint at = [self dragPoint:info];
    if (!_hasDragPos || fabs(at.x - _lastDragPos.x) >= 0.5 ||
        fabs(at.y - _lastDragPos.y) >= 0.5) {
        _lastDragPos = at;
        _hasDragPos = YES;
        [self report:@"drag-over" info:info paths:NO];
    }
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)info
{
    _hasDragPos = NO;
    if (![self files:info].count) [super draggingExited:info];
    else [self report:@"drag-leave" info:nil paths:NO];
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info
{
    return [self files:info].count ? YES : [super prepareForDragOperation:info];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info
{
    _hasDragPos = NO;
    if (![self files:info].count) return [super performDragOperation:info];
    [self report:@"drop" info:info paths:YES];
    return YES;
}

- (void)concludeDragOperation:(id<NSDraggingInfo>)info
{
    if (![self files:info].count) [super concludeDragOperation:info];
}

@end

/* ---- single instance and restart --------------------------------------- */

/* A lock file and a Unix socket in this user's own cache directory (mode 0700,
 * whatever HOME and TMPDIR say). Not the temporary one: macOS deletes files
 * there after three days, and with the lock file gone a second copy could
 * start. No network. */
#define BZ_INSTANCE_MAX (4u << 20)

static BOOL BZOwnPeer(int fd)
{
    uid_t uid;
    gid_t gid;
    return !getpeereid(fd, &uid, &gid) && uid == getuid();
}

static void BZTimeouts(int fd, int seconds)
{
    struct timeval wait = { .tv_sec = seconds };
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
}

/* Sends this launch to the running app. NO when that app did not take it: it
 * is not listening yet, or it is quitting. */
static BOOL BZHandOver(const struct sockaddr_un *addr, NSData *out)
{
    const char *p = out.bytes;
    size_t left = out.length;
    ssize_t n = 0;
    char ack;
    BOOL taken = NO;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return NO;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    BZTimeouts(fd, 3);
    if (!connect(fd, (const struct sockaddr *)addr, sizeof *addr) &&
        BZOwnPeer(fd)) {
        while (left && (n = write(fd, p, left)) > 0) {
            p += n;
            left -= (size_t)n;
        }
        if (!left && !shutdown(fd, SHUT_WR)) {
            do n = read(fd, &ack, 1);
            while (n < 0 && errno == EINTR);
            taken = n == 1;
        }
    }
    close(fd);
    return taken;
}

/* One launch from another process. Runs off the main thread. */
static void BZTakeOver(int client)
{
    NSMutableData *in = [NSMutableData data];
    NSTimeInterval end = NSProcessInfo.processInfo.systemUptime + 3;
    char buf[4096];
    ssize_t got = -1;
    fcntl(client, F_SETFD, FD_CLOEXEC);
    fcntl(client, F_SETFL, 0); /* it has the listener's O_NONBLOCK */
    BZTimeouts(client, 1);
    if (BZOwnPeer(client))
        while (in.length <= BZ_INSTANCE_MAX &&
               NSProcessInfo.processInfo.systemUptime < end &&
               (got = read(client, buf, sizeof buf)) > 0)
            [in appendBytes:buf length:(NSUInteger)got];
    NSString *json = got ? nil /* cut short, too long or not ours */
                         : [[NSString alloc] initWithData:in
                                                 encoding:NSUTF8StringEncoding];
    if (!json.length || gEnded) {
        close(client);
        return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        /* Without the answer the sender waits for this process to end, and
         * then becomes the app itself. */
        if (!gEnded && !gApp.stopping) {
            if (gInstances.count < 32) [gInstances addObject:json];
            (void)!write(client, "1", 1);
            [gApp deliverInstances];
        }
        close(client);
    });
}

int bezel_single_instance(const char *app_id, int argc, const char *const *argv)
{
    char dir[1024], lock_path[1100];
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    struct stat st;
    int lock, fd, tries;
    NSData *out = nil;
    if (!app_id || !*app_id || argc < 0) return -1;
    if (gInstanceSource) return 1;
    size_t n = confstr(_CS_DARWIN_USER_CACHE_DIR, dir, sizeof dir);
    if (!n || n > sizeof dir) return -1;
    snprintf(lock_path, sizeof lock_path, "%sbz-%016zx.lock", dir,
             bezel__hash(app_id));
    if (snprintf(addr.sun_path, sizeof addr.sun_path, "%sbz-%016zx.sock", dir,
                 bezel__hash(app_id)) >= (int)sizeof addr.sun_path)
        return -1;
    lock = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0) return -1;
    if (fstat(lock, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
        close(lock);
        return -1;
    }
    /* The other app may still be starting to listen, or be about to end. */
    for (tries = 0; flock(lock, LOCK_EX | LOCK_NB); tries++) {
        if (!out) {
            NSMutableArray *args = [NSMutableArray array];
            NSString *cwd = NSFileManager.defaultManager.currentDirectoryPath;
            if (argv)
                for (int i = 0; i < argc; i++)
                    [args addObject:BZStr(argv[i]) ?: @""];
            else
                [args addObjectsFromArray:NSProcessInfo.processInfo.arguments];
            for (;;) {
                out = [BZJSON(@{ @"args" : args, @"cwd" : cwd ?: @"" })
                    dataUsingEncoding:NSUTF8StringEncoding];
                if (out.length <= BZ_INSTANCE_MAX || !args.count) break;
                fprintf(stderr, "bezel: the arguments are too long to hand "
                                "over\n");
                [args removeAllObjects];
            }
        }
        if (BZHandOver(&addr, out)) {
            close(lock);
            return 0;
        }
        if (tries >= 250) {
            fprintf(stderr, "bezel: another instance holds the lock but does "
                            "not answer\n");
            close(lock);
            return -1;
        }
        usleep(20000);
    }
    /* The lock is ours, so a socket file is one a dead process left. */
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    unlink(addr.sun_path);
    if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) ||
        fcntl(fd, F_SETFL, O_NONBLOCK) ||
        bind(fd, (struct sockaddr *)&addr, sizeof addr) ||
        chmod(addr.sun_path, 0600) || listen(fd, 16)) {
        if (fd >= 0) close(fd);
        close(lock); /* the lock stays open, and held, only on success */
        return -1;
    }
    gInstances = [NSMutableArray array];
    gInstanceSource = dispatch_source_create(
        DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0,
        dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
    dispatch_source_set_event_handler(gInstanceSource, ^{
        int client = accept(fd, NULL, NULL);
        if (client >= 0) BZTakeOver(client);
    });
    dispatch_source_set_cancel_handler(gInstanceSource, ^{
        close(fd);
    });
    dispatch_resume(gInstanceSource);
    return 1;
}

/* The new process waits for this one to be gone, so that atexit handlers have
 * run and the single-instance lock is free. */
static void BZRelaunch(void)
{
    NSArray<NSString *> *args = NSProcessInfo.processInfo.arguments;
    NSString *exe = NSBundle.mainBundle.executablePath;
    char pid[24], **argv = calloc(args.count + 7, sizeof *argv);
    extern char **environ;
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    NSUInteger i, n = 0;
    if (!argv || !exe) {
        fprintf(stderr, "bezel: could not restart\n");
        free(argv);
        return;
    }
    snprintf(pid, sizeof pid, "%d", getpid());
    argv[n++] = "/bin/sh";
    argv[n++] = "-c";
    argv[n++] = "i=0; while /bin/kill -0 \"$1\" 2>/dev/null && [ $i -lt 600 ]; "
                "do /bin/sleep 0.1; i=$((i+1)); done; shift; exec \"$0\" \"$@\"";
    argv[n++] = (char *)exe.fileSystemRepresentation;
    argv[n++] = pid;
    for (i = 1; i < args.count; i++) argv[n++] = (char *)args[i].UTF8String;
    /* Only stdin, stdout and stderr go along. Any other file the app has open
     * (a terminal, a lock, a socket) would stay open for as long as the new
     * process lives. */
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
    for (int fd = 0; fd < 3; fd++)
        if (fcntl(fd, F_GETFD) >= 0)
            posix_spawn_file_actions_addinherit_np(&files, fd);
    if (posix_spawn(&(pid_t){ 0 }, "/bin/sh", &files, &attr, argv, environ))
        fprintf(stderr, "bezel: could not restart\n");
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    free(argv);
}

int bezel_restart(void)
{
    __block int rc = -1;
    BZOnMainSync(^{
        if (!gApp.started || gApp.stopping) return;
        if (gApp.headless) {
            /* The new process gets the same --eval, which may well ask for
             * another restart: once is enough. */
            if (getenv(BZ_RESTARTED)) return;
            setenv(BZ_RESTARTED, "1", 1);
        }
        gRestart = YES;
        rc = 0;
        [gApp stopWithCode:BEZEL_EXIT_OK];
    });
    return rc;
}

/* ---- C API ------------------------------------------------------------- */

int bezel_set_window_options(const char *json)
{
    id options = BZParse(json);
    if (json && ![options isKindOfClass:NSDictionary.class]) return -1;
    if (BZOptionProblem(options)) return -1;
    gMainOptions = options;
    return 0;
}

char *bezel_window_call(const char *label, const char *op, const char *args_json)
{
    NSString *l = BZStr(label) ?: @"main", *o = BZStr(op);
    id args = BZParse(args_json);
    __block char *out = NULL;
    __block BOOL ran = NO;
    if (![args isKindOfClass:NSDictionary.class]) args = @{};
    if (!o) return bezel_ipc_error("unknown window operation");
    BZOnMainSync(^{
        ran = YES;
        if (gApp && !gApp.stopping) out = [gApp windowOp:o label:l args:args];
        else out = bezel_ipc_error("the app is not running");
    });
    return ran ? out : bezel_ipc_error("the app is not running");
}

void bezel_set_window_handler(BezelWindowHandler handler, void *ctx)
{
    gWindowHandler = handler;
    gWindowCtx = ctx;
}

/* "CmdOrCtrl+Shift+T" to a key equivalent and modifier mask. */
static NSString *BZKey(NSString *accelerator, NSUInteger *mods)
{
    static NSDictionary<NSString *, NSNumber *> *named;
    static dispatch_once_t once;
    NSString *key = nil;
    *mods = 0;
    if (!accelerator.length) return @"";
    dispatch_once(&once, ^{
        named = @{ @"enter" : @13, @"escape" : @27, @"space" : @32, @"tab" : @9,
                   @"backspace" : @8, @"delete" : @(NSDeleteFunctionKey),
                   @"plus" : @'+', @"up" : @(NSUpArrowFunctionKey),
                   @"down" : @(NSDownArrowFunctionKey),
                   @"left" : @(NSLeftArrowFunctionKey),
                   @"right" : @(NSRightArrowFunctionKey) };
    });
    for (NSString *part in [accelerator componentsSeparatedByString:@"+"]) {
        NSString *p = part.lowercaseString;
        int f;
        if (key) return nil; /* the key comes last */
        if ([@[ @"cmdorctrl", @"cmd", @"command", @"super" ] containsObject:p])
            *mods |= NSEventModifierFlagCommand;
        else if ([p isEqualToString:@"shift"]) *mods |= NSEventModifierFlagShift;
        else if ([p isEqualToString:@"alt"] || [p isEqualToString:@"option"])
            *mods |= NSEventModifierFlagOption;
        else if ([p isEqualToString:@"ctrl"] || [p isEqualToString:@"control"])
            *mods |= NSEventModifierFlagControl;
        else if (p.length == 1)
            key = p;
        else if (named[p])
            key = [NSString stringWithFormat:@"%C", named[p].unsignedShortValue];
        else if ([p hasPrefix:@"f"] &&
                 (f = [p substringFromIndex:1].intValue) >= 1 && f <= 20 &&
                 [[NSString stringWithFormat:@"f%d", f] isEqualToString:p])
            key = [NSString stringWithFormat:@"%C",
                            (unichar)(NSF1FunctionKey + f - 1)];
        else
            return nil;
    }
    return key;
}

int bezel_menu_add(const char *menu, const char *id_, const char *title,
                   const char *accelerator)
{
    NSString *m = BZStr(menu), *i = BZStr(id_), *t = BZStr(title);
    NSUInteger mods = 0;
    NSString *key = BZKey(BZStr(accelerator), &mods);
    if (!m.length || !i.length || !t.length || !key) return -1;
    NSArray *spec = @[ m, i, t, key, @(mods) ];
    BZOnMain(^{
        if (!gMenuItems) gMenuItems = [NSMutableArray array];
        [gMenuItems addObject:spec];
        if (gApp.started) [gApp buildMenu];
    });
    return 0;
}

static NSString *BZMenuOptionProblem(NSDictionary *o)
{
    for (id key in o) {
        if (![key isKindOfClass:NSString.class]) return @"bad menu option";
        if ([key isEqualToString:@"windowClose"]) {
            if (![o[key] isKindOfClass:NSNumber.class] ||
                CFGetTypeID((__bridge CFTypeRef)o[key]) != CFBooleanGetTypeID())
                return @"windowClose must be boolean";
        } else if ([key isEqualToString:@"order"]) {
            if (![o[key] isKindOfClass:NSArray.class])
                return @"order must be an array of menu titles";
            for (id t in o[key])
                if (![t isKindOfClass:NSString.class] || ![t length])
                    return @"order must be an array of menu titles";
        } else {
            return @"unknown menu option";
        }
    }
    return nil;
}

int bezel_set_menu_options(const char *json)
{
    id options = BZParse(json);
    if (json && ![options isKindOfClass:NSDictionary.class]) return -1;
    if (options && BZMenuOptionProblem(options)) return -1;
    BZOnMain(^{
        gMenuOptions = options;
        if (gApp.started) [gApp buildMenu];
    });
    return 0;
}

int bezel_set_media_permissions(uint32_t mask)
{
    gMedia = mask;
    return 0;
}

char *bezel_resource_path(const char *name)
{
    char norm[BEZEL__PATH_MAX];
    size_t n = name ? strlen(name) : 0;
    if (!n || name[n - 1] == '/' ||
        (name[n - 1] == '.' && (n == 1 || name[n - 2] == '/')) ||
        bezel__normalize_path(name, 0, norm, sizeof norm))
        return NULL;
    NSString *path = [NSBundle.mainBundle.resourcePath
        stringByAppendingString:BZStr(norm) ?: @""];
    return [NSFileManager.defaultManager fileExistsAtPath:path] ? BZDup(path)
                                                                : NULL;
}

int bezel_open_url(const char *url)
{
    NSURL *u = url ? [NSURL URLWithString:BZStr(url) ?: @""] : nil;
    NSString *scheme = u.scheme.lowercaseString;
    __block BOOL ok = bezel__g.headless != 0;
    if (![scheme isEqualToString:@"https"] && ![scheme isEqualToString:@"http"] &&
        ![scheme isEqualToString:@"mailto"] && ![scheme isEqualToString:@"tel"])
        return -1;
    if (!bezel__g.headless)
        BZOnMainSync(^{ ok = [[NSWorkspace sharedWorkspace] openURL:u]; });
    return ok ? 0 : -1;
}

/* Where a dialog starts. A path that is not a folder starts in its folder,
 * and names the file in a save dialog. Relative paths are ignored. */
static void BZStartAt(NSSavePanel *panel, NSString *path, BOOL save)
{
    BOOL folder = NO;
    if (!path.isAbsolutePath) return;
    if ([NSFileManager.defaultManager fileExistsAtPath:path
                                           isDirectory:&folder] && folder) {
        panel.directoryURL = [NSURL fileURLWithPath:path isDirectory:YES];
        return;
    }
    panel.directoryURL =
        [NSURL fileURLWithPath:path.stringByDeletingLastPathComponent
                   isDirectory:YES];
    if (save) panel.nameFieldStringValue = path.lastPathComponent;
}

char *bezel_dialog_save(const char *options_json)
{
    NSDictionary *o = BZParse(options_json);
    __block char *out = NULL;
    if (bezel__g.headless || ![o isKindOfClass:NSDictionary.class]) return NULL;
    BZOnMainSync(^{
        NSSavePanel *panel = [NSSavePanel savePanel];
        NSString *name = BZText(o, @"defaultName");
        panel.canCreateDirectories = YES;
        if (BZText(o, @"title")) panel.message = BZText(o, @"title");
        BZStartAt(panel, BZText(o, @"defaultPath"), YES);
        if (name.length) panel.nameFieldStringValue = name.lastPathComponent;
        if ([panel runModal] == NSModalResponseOK)
            out = BZDup(BZJSON(panel.URL.path));
    });
    return out;
}

char *bezel_dialog_open(const char *options_json)
{
    NSDictionary *o = BZParse(options_json);
    __block char *out = NULL;
    if (bezel__g.headless || ![o isKindOfClass:NSDictionary.class]) return NULL;
    BZOnMainSync(^{
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        NSMutableArray<UTType *> *types = [NSMutableArray array];
        for (NSString *raw in
             [BZText(o, @"extensions") componentsSeparatedByString:@","]) {
            UTType *type = [UTType typeWithFilenameExtension:
                [raw stringByTrimmingCharactersInSet:
                    [NSCharacterSet characterSetWithCharactersInString:@" ."]]];
            if (type) [types addObject:type];
        }
        panel.canChooseDirectories = BZFlag(o, @"directory", NO);
        panel.canChooseFiles = !panel.canChooseDirectories;
        panel.allowsMultipleSelection = BZFlag(o, @"multiple", NO);
        if (types.count) panel.allowedContentTypes = types;
        if (BZText(o, @"title")) panel.message = BZText(o, @"title");
        BZStartAt(panel, BZText(o, @"defaultPath"), NO);
        if ([panel runModal] != NSModalResponseOK) return;
        out = BZDup(BZJSON(panel.allowsMultipleSelection
                               ? [panel.URLs valueForKey:@"path"]
                               : (id)panel.URL.path));
    });
    return out;
}

static NSApplicationActivationPolicy BZPolicy(BOOL headless)
{
    return headless || gNoDock ? NSApplicationActivationPolicyAccessory
                               : NSApplicationActivationPolicyRegular;
}

int bezel_set_dock_icon(int visible)
{
    BZOnMain(^{
        gNoDock = !visible;
        if (!gApp || gApp.headless) return;
        [NSApp setActivationPolicy:BZPolicy(NO)];
        /* the menu bar comes back only with an activation */
        if (visible && gApp.started) [NSApp activateIgnoringOtherApps:YES];
    });
    return 0;
}

int bezel_app_activate(void)
{
    BZOnMain(^{
        if (gApp.started && !gApp.headless)
            [NSApp activateIgnoringOtherApps:YES];
    });
    return 0;
}

int bezel_app_hide(void)
{
    BZOnMain(^{
        if (gApp.started && !gApp.headless) [NSApp hide:nil];
    });
    return 0;
}

int bezel_set_page_origin(const char *origin)
{
    NSString *before = BZStr(bezel__origin());
    if (gApp || bezel__set_origin(origin)) return -1;
    if (origin && [WKWebView handlesURLScheme:BZScheme()]) {
        bezel__set_origin(before.UTF8String);
        return -1;
    }
    return 0;
}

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
        bezel__g.eval_window = BZEvalWindow;
        bezel__g.send_data = BZSendData;
        bezel__g.take_data = BZTakeData;

        /* Before AppKit registers it: the system would list it as an app with
         * a Dock icon until the policy below is set. TransformProcessType is
         * too late, as it registers the process first. */
        if (cfg->headless || gNoDock)
            CFDictionarySetValue((CFMutableDictionaryRef)
                                     CFBundleGetInfoDictionary(CFBundleGetMainBundle()),
                                 CFSTR("LSUIElement"), CFSTR("1"));
        NSApplication *app = [NSApplication sharedApplication];
        gApp = [[BezelApp alloc] initWithConfig:cfg
                                          entry:entry
                                           eval:eval.length ? eval : nil
                                     screenshot:shot.length ? shot : nil
                                     autoExitMs:auto_exit_ms];
        [app setActivationPolicy:BZPolicy(cfg->headless)];
        app.delegate = gApp;
        gEnded = NO;
        code = bezel__start_app();
        if (code) [gApp stopWithCode:code];
        /* Before the run loop, so the window does not wait for the event that
         * tells AppKit the launch has finished. */
        if (!gApp.stopping) [gApp start];
        if (!gApp.stopping) [app run]; /* -run would forget an earlier stop */

        code = gApp.exitCode;
        gEnded = YES;
        [gApp teardown];
        app.delegate = nil;
        gApp = nil;
        fflush(stdout);
        if (gRestart) {
            gRestart = NO;
            BZRelaunch();
        }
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

static int BZEvalWindow(uint32_t serial, const char *js)
{
    NSString *source = BZStr(js);
    if (!source) return -1;
    BZOnMain(^{
        [[gApp paneSerial:serial].webView evaluateJavaScript:source
                                          completionHandler:nil];
    });
    return 0;
}

/* NULL `label` means every window; a valid label for a closed window is a no-op. */
static BOOL BZCanEmit(NSString *to)
{
    return to ? gApp != nil : gApp.webView != nil;
}

/* An event whose value the page fetches: large JSON, or raw bytes. */
static int BZEmitData(NSString *to, const char *name, const void *data,
                      size_t len, int bytes)
{
    if ([NSThread isMainThread] && !BZCanEmit(to)) return -1;
    NSData *body = [NSData dataWithBytes:data length:len];
    NSString *head = [NSString
        stringWithFormat:@"window.__bezel&&window.__bezel._b(\"%s\",", name];
    if (!body || !head) return -1;
    BZOnMain(^{
        for (BezelPane *p in gApp.panes)
            if (!to || [p.label isEqualToString:to])
                BZSendBody(p.serial, head, body, bytes);
    });
    return 0;
}

static int BZEmit(const char *label, const char *name, const char *json)
{
    if (label && !bezel__label_valid(label)) return -1;
    NSString *to = BZStr(label);
    if (label && !to) return -1;
    if (json && strlen(json) >= BEZEL__LARGE)
        return bezel__name_valid(name) && bezel__json_valid(json)
                   ? BZEmitData(to, name, json, strlen(json), 0) : -1;
    char *js = bezel__event_js(name, json);
    NSString *source = BZStr(js);
    bezel_free(js);
    if (!source) return -1;
    if ([NSThread isMainThread] && !BZCanEmit(to)) return -1;
    BZOnMain(^{
        for (BezelPane *p in gApp.panes)
            if (!to || [p.label isEqualToString:to])
                [p.webView evaluateJavaScript:source completionHandler:nil];
    });
    return 0;
}

int bezel_emit_bytes(const char *label, const char *name, const void *bytes,
                     size_t len)
{
    NSString *to = BZStr(label);
    if ((label && (!to || !bezel__label_valid(label))) ||
        !bezel__name_valid(name) || (!bytes && len))
        return -1;
    return BZEmitData(to, name, bytes, len, 1);
}

int bezel_emit_event(const char *name, const char *json)
{
    return BZEmit(NULL, name, json);
}

int bezel_emit_event_to(const char *label, const char *name, const char *json)
{
    return label ? BZEmit(label, name, json) : -1;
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
    BZChangeTray(t || tip ? @{ @"title" : t ?: (id)NSNull.null,
                               @"tooltip" : tip ?: (id)NSNull.null }
                          : nil);
    return 0;
}

int bezel_tray_update(const char *json)
{
    id o = BZParse(json);
    if (!json || o == NSNull.null) {
        BZChangeTray(nil);
        return 0;
    }
    if (![o isKindOfClass:NSDictionary.class]) return -1;
    NSMutableDictionary *change = [NSMutableDictionary dictionary];
    for (NSString *key in o) {
        id v = o[key];
        BOOL text = [@[ @"title", @"tooltip", @"icon" ] containsObject:key];
        BOOL flag = [@[ @"template", @"menuOnLeftClick" ] containsObject:key];
        if (!text && !flag && ![key isEqualToString:@"menu"]) return -1;
        if (v != NSNull.null &&
            ((text && ![v isKindOfClass:NSString.class]) ||
             (flag && ![v isKindOfClass:NSNumber.class]) ||
             (!text && !flag && !BZTrayItemsValid(v, 0))))
            return -1;
        if ([key isEqualToString:@"icon"]) {
            NSImage *image = v == NSNull.null ? nil : BZTrayImage(v);
            if (v != NSNull.null && !image) {
                fprintf(stderr, "bezel: cannot read the tray icon %s\n",
                        [v UTF8String] ?: "");
                return -1;
            }
            change[@"image"] = image ?: (id)NSNull.null;
        } else {
            change[key] = v;
        }
    }
    BZChangeTray(change);
    return 0;
}

int bezel_screenshot_png(const char *out_path)
{
    NSString *path = BZStr(out_path);
    __block atomic_int state = 0; /* 0 pending, 1 written, -1 failed */

    if (!path.length) return -1;
    if ([NSThread isMainThread]) {
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:10.0];
        if (!gApp.webView) return -1;
        [gApp snapshotToPath:path
                  completion:^(BOOL ok) { atomic_store(&state, ok ? 1 : -1); }];
        /* The snapshot completes on this thread, so keep its loop turning. */
        while (atomic_load(&state) == 0 && deadline.timeIntervalSinceNow > 0)
            [[NSRunLoop currentRunLoop]
                   runMode:NSDefaultRunLoopMode
                beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    } else {
        if (gEnded) return -1;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block atomic_int taken = 0;
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:10.0];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (atomic_exchange(&taken, 1)) return;
            if (!gApp.webView) {
                atomic_store(&state, -1);
                dispatch_semaphore_signal(sem);
                return;
            }
            [gApp snapshotToPath:path
                      completion:^(BOOL ok) {
                          atomic_store(&state, ok ? 1 : -1);
                          dispatch_semaphore_signal(sem);
                      }];
        });
        while (dispatch_semaphore_wait(
            sem, dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC))) {
            if (gEnded && !atomic_exchange(&taken, 1)) return -1;
            if (gEnded || deadline.timeIntervalSinceNow <= 0) break;
        }
    }
    return atomic_load(&state) == 1 ? 0 : -1;
}

#pragma clang attribute pop
