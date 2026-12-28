/* SPDX-License-Identifier: Apache-2.0
 * The desktop features on macOS, driven headless: every window is transparent,
 * click-through and behind everything. The backend is included so that a test
 * can play AppKit's part (a file drop, a menu choice, a media request). */
#include <libproc.h>
#include "../platform/macos/bezel_macos.m"
#include <pthread.h>
#include <signal.h>

static NSMutableArray<NSString *> *gSeen; /* native window events */

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static BOOL gHandleReopen;

static int on_window(const char *label, const char *event, const char *json, void *ctx)
{
    (void)ctx;
    [gSeen addObject:[NSString stringWithFormat:@"%s:%s:%s", label, event, json]];
    return (!strcmp(label, "stubborn") && !strcmp(event, "close-requested")) ||
           (gHandleReopen && !strcmp(event, "reopen"));
}

/* What a drag hands to a view. */
@interface FakeDrag : NSObject
@property(nonatomic, strong) NSPasteboard *draggingPasteboard;
@property(nonatomic) NSPoint draggingLocation;
@end
@implementation FakeDrag
@end

@interface FakeOrigin : NSObject
@end
@implementation FakeOrigin
- (NSString *)protocol { return @"bezel"; }
- (NSString *)host { return @"app"; }
- (NSInteger)port { return 0; }
- (BOOL)isMainFrame { return YES; }
@end

static NSString *drop(NSString *label, NSArray<NSString *> *paths)
{
    WKWebView *view = [gApp paneNamed:label].webView;
    if (![view isKindOfClass:BezelDropView.class]) /* WebKit's own handling */
        return BZJSON(@{ @"kind" : NSStringFromClass(view.class) });
    FakeDrag *drag = [FakeDrag new];
    NSMutableArray *urls = [NSMutableArray array];
    for (NSString *p in paths) [urls addObject:[NSURL fileURLWithPath:p]];
    drag.draggingPasteboard = [NSPasteboard pasteboardWithUniqueName];
    [drag.draggingPasteboard writeObjects:urls];
    /* 30 across and 40 down from the top left of the page */
    drag.draggingLocation = [view convertPoint:NSMakePoint(30, view.isFlipped ? 40 : view.bounds.size.height - 40) toView:nil];
    id<NSDraggingInfo> info = (id<NSDraggingInfo>)drag;
    NSDragOperation entered = [view draggingEntered:info];
    /* Same position is throttled; moving emits drag-over once. */
    CHECK([view draggingUpdated:info] == NSDragOperationCopy);
    drag.draggingLocation = [view convertPoint:NSMakePoint(45, view.isFlipped ? 55 : view.bounds.size.height - 55) toView:nil];
    CHECK([view draggingUpdated:info] == NSDragOperationCopy);
    CHECK([view draggingUpdated:info] == NSDragOperationCopy);
    drag.draggingLocation = [view convertPoint:NSMakePoint(30, view.isFlipped ? 40 : view.bounds.size.height - 40) toView:nil];
    [view draggingExited:info];
    BOOL dropped = [view performDragOperation:info];
    [drag.draggingPasteboard releaseGlobally];
    return BZJSON(@{ @"kind" : NSStringFromClass(view.class),
                     @"copy" : @((BOOL)(entered == NSDragOperationCopy)), @"dropped" : @(dropped) });
}

static NSMenuItem *menu_item(NSString *menu, NSString *title)
{
    for (NSMenuItem *top in NSApp.mainMenu.itemArray)
        if ([top.submenu.title isEqualToString:menu])
            return [top.submenu itemWithTitle:title];
    return nil;
}

static int never_quits(const char *window, const char *event, const char *json, void *ctx)
{
    if (strcmp(event, "quit-requested")) return 0;
    CHECK(!strcmp(json, "{\"session\":true}"));
    return 1;
}
static int tidy_first(const char *window, const char *event, const char *json, void *ctx)
{
    if (!never_quits(window, event, json, ctx)) return 0;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2),
                   dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{ puts("tidied"); bezel_quit(0); });
    return 1;
}
static void said_goodbye(void) { puts("goodbye"); }

static void answer_later(uint64_t ticket, int ms, NSString *json, BOOL ok)
{
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, ms * NSEC_PER_MSEC),
                   dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
        CHECK(![NSThread isMainThread]);
        if (ok) CHECK(!bezel_ipc_resolve(ticket, json.UTF8String));
        else CHECK(!bezel_ipc_reject(ticket, json.UTF8String));
    });
}


/* JSON of about `n` bytes with quotes, escapes and non-ASCII in it. */
static NSString *big_json(int n)
{
    NSString *row = @"{\"id\":123456,\"text\":\"\\\"quoted\\\" caf\u00e9 \u2014 line\\n\"}";
    NSMutableString *s = [NSMutableString stringWithString:@"["];
    NSUInteger each = [row lengthOfBytesUsingEncoding:NSUTF8StringEncoding] + 1;
    for (NSUInteger i = 0; i < n / each + 1; i++)
        [s appendFormat:@"%@%@", i ? @"," : @"", row];
    [s appendString:@"]"];
    return s;
}

static NSData *pattern(int n)
{
    NSMutableData *d = [NSMutableData dataWithLength:(NSUInteger)n];
    uint8_t *b = d.mutableBytes;
    for (int i = 0; i < n; i++) b[i] = (uint8_t)i;
    return d;
}

static NSData *png(int side)
{
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL pixelsWide:side pixelsHigh:side bitsPerSample:8
                 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

static NSDictionary *tray_items(NSMenu *menu)
{
    NSMutableArray *all = [NSMutableArray array];
    for (NSMenuItem *i in menu.itemArray) {
        if (i.separatorItem) { [all addObject:@"-"]; continue; }
        [all addObject:[NSString stringWithFormat:@"%@%@%@%@", i.title,
            i.enabled ? @"" : @" off", i.state == NSControlStateValueOn ? @" on" : @"",
            i.submenu ? [NSString stringWithFormat:@" (%ld)", (long)i.submenu.numberOfItems] : @""]];
    }
    return @{ @"items" : all };
}

/* What the headless run cannot show: the button, a panel, a title bar. */
static NSString *native_checks(void)
{
    /* starting folders */
    NSString *dir = NSTemporaryDirectory().stringByStandardizingPath;
    NSOpenPanel *open = [NSOpenPanel openPanel];
    BZStartAt(open, dir, NO);
    CHECK([open.directoryURL.path.stringByResolvingSymlinksInPath isEqualToString:dir.stringByResolvingSymlinksInPath]);
    NSSavePanel *save = [NSSavePanel savePanel];
    BZStartAt(save, [dir stringByAppendingPathComponent:@"report.txt"], YES);
    CHECK([save.directoryURL.path.stringByResolvingSymlinksInPath isEqualToString:dir.stringByResolvingSymlinksInPath]);
    CHECK([save.nameFieldStringValue isEqualToString:@"report.txt"]);
    CHECK(!bezel_dialog_save("{\"defaultPath\":\"/tmp\"}")); /* headless */

    /* the button of the tray item */
    NSButton *button = [NSButton new];
    BZTrayDress(button, gTray, @"App");
    CHECK(button.image && button.image.template && button.image.size.height == 18);
    CHECK(!button.title.length && button.imagePosition == NSImageOnly);
    CHECK([button.toolTip isEqualToString:@"tip"]);
    BZTrayDress(button, @{ @"title" : @"Rec" }, @"App");
    CHECK(!button.image && [button.title isEqualToString:@"Rec"]);
    BZTrayDress(button, @{}, @"App");
    CHECK([button.title isEqualToString:@"App"]);

    /* window buttons, on a window that is never ordered in */
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 500, 300)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskFullSizeContentView
          backing:NSBackingStoreBuffered defer:NO];
    w.releasedWhenClosed = NO;
    NSButton *close = [w standardWindowButton:NSWindowCloseButton];
    NSButton *mini = [w standardWindowButton:NSWindowMiniaturizeButton];
    CGFloat step = NSMinX(mini.frame) - NSMinX(close.frame);
    BZPlaceButtons(w, @{ @"trafficLightPosition" : @{ @"x" : @14, @"y" : @25 } });
    CHECK(NSMinX(close.frame) == 14 && NSMinX(mini.frame) == 14 + step);
    CHECK(NSHeight(close.superview.superview.frame) == NSHeight(close.frame) + 25);
    CGFloat scale = w.backingScaleFactor > 0 ? w.backingScaleFactor : 1.0;
    CGFloat centered_y = floor((NSHeight(close.superview.bounds) - NSHeight(close.frame)) * scale / 2.0) / scale;
    CHECK(NSMinY(close.frame) == centered_y && NSMinY(mini.frame) == centered_y);
    /* Simulate AppKit moving close before mini during layout: spacing must stay Apple's default step */
    [close setFrameOrigin:NSMakePoint(9, NSHeight(close.superview.bounds) - NSHeight(close.frame) - 9)];
    BZPlaceButtons(w, @{ @"trafficLightPosition" : @{ @"x" : @14, @"y" : @25 } });
    NSButton *zoom = [w standardWindowButton:NSWindowZoomButton];
    CHECK(NSMinX(close.frame) == 14 && NSMinX(mini.frame) == 14 + step &&
          (!zoom || NSMinX(zoom.frame) == 14 + step * 2) &&
          NSMinY(close.frame) == centered_y && NSMinY(mini.frame) == centered_y);

    /* trafficLightsDimmed: native buttons stay at alpha 0.01 (clickable, pass-through overlay) until hover */
    NSDictionary *dimOpts = @{ @"trafficLightPosition" : @{ @"x" : @14, @"y" : @25 }, @"trafficLightsDimmed" : @YES };
    BZPlaceButtons(w, dimOpts);
    BZDimButtonsView *ov = objc_getAssociatedObject(w, kBZDimViewKey);
    CHECK(ov != nil && !ov.hidden && ov.rects.count == 3);
    CHECK(close.alphaValue == 0.01 && mini.alphaValue == 0.01 && zoom.alphaValue == 0.01);
    CHECK([ov hitTest:NSMakePoint(NSMidX(ov.bounds), NSMidY(ov.bounds))] == nil);
    ov.hovered = YES;
    [ov applyAlpha];
    CHECK(close.alphaValue == 1.0 && mini.alphaValue == 1.0 && zoom.alphaValue == 1.0);
    ov.hovered = NO;
    [ov applyAlpha];
    CHECK(close.alphaValue == 0.01);
    /* Simulate fullscreen/minimize hiding while hovered: re-showing resets hovered to NO */
    ov.hovered = YES;
    ov.hidden = YES;
    BZPlaceButtons(w, dimOpts);
    CHECK(!ov.hidden && !ov.hovered && close.alphaValue == 0.01);
    /* Turning dimmed off restores alpha even if overlay was detached */
    [ov removeFromSuperview];
    BZPlaceButtons(w, @{ @"trafficLightPosition" : @{ @"x" : @14, @"y" : @25 } });
    CHECK(objc_getAssociatedObject(w, kBZDimViewKey) == nil);
    CHECK(close.alphaValue == 1.0 && mini.alphaValue == 1.0 && zoom.alphaValue == 1.0);

    BZPlaceButtons(w, @{ @"trafficLightPosition" : @{ @"x" : @1e300, @"y" : @-1e300 } });
    CHECK(NSMinX(close.frame) == 1000); /* a page may send any number */

    CHECK(BZPolicy(NO) == NSApplicationActivationPolicyRegular);
    CHECK(!bezel_set_dock_icon(0) && BZPolicy(NO) == NSApplicationActivationPolicyAccessory);
    CHECK(!bezel_set_dock_icon(1) && BZPolicy(NO) == NSApplicationActivationPolicyRegular);
    CHECK(!bezel_app_activate() && !bezel_app_hide()); /* headless: nothing moves */
    CHECK(bezel_set_page_origin("tauri://localhost") == -1); /* not while running */
    return @"ok";
}

static double footprint(pid_t pid)
{
    struct rusage_info_v4 use;
    CHECK(!proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&use));
    return (double)use.ri_phys_footprint / (1 << 20);
}

static char *on_ipc(const char *cmd, const char *payload, void *ctx)
{
    NSDictionary *a = BZParse(payload);
    NSString *c = BZStr(cmd);
    (void)ctx;
    if (![a isKindOfClass:NSDictionary.class]) a = @{};
    if ([c isEqualToString:@"who"]) return BZDup(BZJSON(BZStr(bezel_ipc_window())));
    if ([c isEqualToString:@"later"]) {
        uint64_t t = bezel_ipc_defer();
        if (!t) return NULL;
        answer_later(t, BZNum(a, @"ms").intValue, BZText(a, @"text") ?: BZJSON(a[@"value"]),
                     BZFlag(a, @"ok", YES));
        return bezel_ipc_error("ignored after a defer");
    }
    if ([c isEqualToString:@"evalIn"]) { /* run a script in another window */
        uint64_t t = bezel_ipc_defer();
        [[gApp paneNamed:BZText(a, @"label")].webView
            callAsyncJavaScript:BZText(a, @"js") arguments:nil inFrame:nil
                 inContentWorld:WKContentWorld.pageWorld
              completionHandler:^(id result, NSError *error) {
                  if (error) bezel_ipc_reject(t, [error.userInfo[@"WKJavaScriptExceptionMessage"] description].UTF8String);
                  else bezel_ipc_resolve(t, BZJSON(result ?: NSNull.null).UTF8String);
              }];
        return NULL;
    }
    if ([c isEqualToString:@"seen"]) {
        NSString *all = BZJSON(gSeen);
        [gSeen removeAllObjects];
        return BZDup(all);
    }
    if ([c isEqualToString:@"emit"]) {
        int rc = BZText(a, @"to") ? bezel_emit_event_to(BZText(a, @"to").UTF8String, "hello", "7")
                                  : bezel_emit_event("hello", "8");
        return BZDup(BZJSON(@(rc)));
    }
    if ([c isEqualToString:@"drop"]) return BZDup(drop(BZText(a, @"label"), a[@"paths"]));
    if ([c isEqualToString:@"menu"]) {
        NSMenuItem *i = menu_item(BZText(a, @"menu"), BZText(a, @"title"));
        if (!i) return NULL;
        NSString *info = BZJSON(@{ @"key" : i.keyEquivalent, @"mods" : @(i.keyEquivalentModifierMask),
                                   @"action" : i.action ? NSStringFromSelector(i.action) : @"",
                                   @"at" : @([i.menu indexOfItem:i]), @"of" : @(i.menu.numberOfItems) });
        if (BZFlag(a, @"choose", NO)) [i.menu performActionForItemAtIndex:[i.menu indexOfItem:i]];
        return BZDup(info);
    }
    if ([c isEqualToString:@"menuAdd"])
        return BZDup(BZJSON(@(bezel_menu_add("Tools", "late", "Added Late", "CmdOrCtrl+Shift+L"))));
    if ([c isEqualToString:@"fail"]) {
        if (BZFlag(a, @"later", NO)) {
            uint64_t t = bezel_ipc_defer();
            CHECK(bezel_ipc_reject_json(t, "{") == -1);
            CHECK(!bezel_ipc_reject_json(t, "{\"code\":\"late\",\"n\":[1]}"));
            return NULL;
        }
        return bezel_ipc_error_json(BZText(a, @"json").UTF8String);
    }
    if ([c isEqualToString:@"big"]) {
        NSString *json = big_json(BZNum(a, @"n").intValue);
        if (!BZFlag(a, @"later", NO)) return BZDup(json);
        uint64_t t = bezel_ipc_defer();
        NSUInteger held = gBlobs.count;
        BOOL fetches = ![gApp paneNamed:BZStr(bezel_ipc_window())]->noFetch;
        CHECK(!bezel_ipc_resolve(t, json.UTF8String));
        /* it waits to be fetched; no script carried it */
        CHECK(gBlobs.count == held + fetches);
        return NULL;
    }
    if ([c isEqualToString:@"padded"]) /* valid JSON that starts on a new line */
        return BZDup([@"\n\n " stringByAppendingString:big_json(1 << 19)]);
    if ([c isEqualToString:@"leave"]) { /* replies to a page that goes away meanwhile */
        BezelPane *p = [gApp paneNamed:BZText(a, @"label")];
        NSString *json = big_json(1 << 20);
        uint64_t t = (uint64_t)p.serial << 48 | 1; /* no page waits for call 1 */
        for (int i = 0; i < 5; i++) CHECK(!bezel_ipc_resolve(t, json.UTF8String));
        CHECK(gBlobs.count == 5);
        if (BZFlag(a, @"reload", NO)) [p.webView reload];
        for (int i = 0; i < 5; i++)
            CHECK(!bezel_emit_event_to(p.label.UTF8String, "gone", json.UTF8String));
        if (BZFlag(a, @"close", NO)) CHECK(!bezel_window_call(p.label.UTF8String, "destroy", NULL));
        return NULL;
    }
    if ([c isEqualToString:@"footprints"]) /* MB, of the app and of its page's process */
        return BZDup(BZJSON(@[ @(footprint(getpid())),
            @(footprint([[gApp.webView valueForKey:@"_webProcessIdentifier"] intValue])) ]));
    if ([c isEqualToString:@"expect"]) /* what "big" sent, for comparison */
        return BZDup(BZJSON(@([BZParse(big_json(BZNum(a, @"n").intValue).UTF8String) count])));
    if ([c isEqualToString:@"emit_unlistened"]) {
        static const uint8_t raw[4096] = { 7 };
        CHECK(!bezel_emit_bytes("main", "nobody_listens", raw, sizeof raw));
        return NULL;
    }
    if ([c isEqualToString:@"many_bytes"]) { /* more than a slow page has fetched when the last one is sent */
        for (int i = 0; i < 1200; i++) {
            uint8_t raw[4] = { (uint8_t)i, (uint8_t)(i >> 8), 0, 0 };
            CHECK(!bezel_emit_bytes("main", "many", raw, sizeof raw));
        }
        return NULL;
    }
    if ([c isEqualToString:@"waiting"]) return BZDup(BZJSON(@(gBlobs.count)));
    if ([c isEqualToString:@"bytes"]) {
        NSData *d = pattern(BZNum(a, @"n").intValue);
        uint64_t t = bezel_ipc_defer();
        if (BZFlag(a, @"thread", NO)) {
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                CHECK(!bezel_ipc_resolve_bytes(t, d.bytes, d.length));
            });
        } else {
            CHECK(!bezel_ipc_resolve_bytes(t, d.bytes, d.length));
        }
        return NULL;
    }
    if ([c isEqualToString:@"burst"]) { /* small, bytes, large, small: in order */
        const char *to = BZText(a, @"to").UTF8String;
        NSData *d = pattern(5);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            CHECK(!bezel_emit_event("seq", "1"));
            CHECK(!bezel_emit_bytes(to, "seq", d.bytes, d.length));
            CHECK(!bezel_emit_event("seq", big_json(3 << 18).UTF8String));
            CHECK(!bezel_emit_event("seq", "4"));
        });
        return NULL;
    }
    if ([c isEqualToString:@"badBytes"])
        return BZDup(BZJSON(@[ @(bezel_emit_bytes("bad label", "n", "x", 1)),
                               @(bezel_emit_bytes(NULL, "a b", "x", 1)),
                               @(bezel_ipc_resolve_bytes(0, "x", 1)) ]));
    if ([c isEqualToString:@"blobFor"]) { /* a value waiting for the main window */
        if (!gBlobs) gBlobs = [NSMutableDictionary dictionary];
        gBlobs[@"t"] = @[ @([gApp paneNamed:@"main"].serial),
                          [@"7" dataUsingEncoding:NSUTF8StringEncoding], @NO ];
        return NULL;
    }
    if ([c isEqualToString:@"tray"]) {
        NSString *json = BZText(a, @"json");
        int rc = bezel_tray_update(json.UTF8String);
        NSMutableDictionary *r = [@{ @"rc" : @(rc), @"set" : gTray ? @YES : @NO } mutableCopy];
        if (gTrayMenu) [r addEntriesFromDictionary:tray_items(gTrayMenu)];
        return BZDup(BZJSON(r));
    }
    if ([c isEqualToString:@"trayThreads"]) {
        uint64_t t = bezel_ipc_defer();
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
            dispatch_apply(400, DISPATCH_APPLY_AUTO, ^(size_t i) {
                char json[128];
                snprintf(json, sizeof json, "{\"icon\":\"tray.png\",\"title\":\"%zu\",\"menu\":[{\"id\":\"a\",\"title\":\"%zu\"}]}", i, i);
                CHECK(!bezel_tray_update(i % 7 ? json : NULL));
                CHECK(!bezel_menu_add("Tools", "thread", "Thread", NULL));
                CHECK(!bezel_set_dock_icon(i & 1) && !bezel_app_activate());
            });
            CHECK(!bezel_set_dock_icon(1) && !bezel_tray_update("{\"menu\":[{\"id\":\"z\",\"title\":\"Last\"}]}"));
            dispatch_async(dispatch_get_main_queue(), ^{
                bezel_ipc_resolve(t, BZJSON(tray_items(gTrayMenu)).UTF8String);
            });
        });
        return NULL;
    }
    if ([c isEqualToString:@"traySet"]) {
        bezel_tray_set(BZText(a, @"title").UTF8String, NULL);
        NSMutableDictionary *r = [@{ @"set" : gTray ? @YES : @NO } mutableCopy];
        if (gTrayMenu) [r addEntriesFromDictionary:tray_items(gTrayMenu)];
        return BZDup(BZJSON(r));
    }
    if ([c isEqualToString:@"trayChoose"]) {
        NSInteger at = [gTrayMenu indexOfItemWithTitle:BZText(a, @"title")];
        CHECK(at >= 0);
        [gTrayMenu performActionForItemAtIndex:at];
        return NULL;
    }
    if ([c isEqualToString:@"trayClick"])
        return BZDup(BZJSON([gApp trayClick:BZText(a, @"button")] ? @YES : @NO));
    if ([c isEqualToString:@"native"]) return BZDup(BZJSON(native_checks()));
    if ([c isEqualToString:@"effect"]) {
        NSVisualEffectView *fx = [gApp paneNamed:BZText(a, @"label")].effect;
        return fx ? BZDup(BZJSON(@[ @(fx.material), @(fx.state) ])) : NULL;
    }
    if ([c isEqualToString:@"reopen"]) {
        gHandleReopen = BZFlag(a, @"handled", NO);
        BOOL r = [gApp applicationShouldHandleReopen:NSApp hasVisibleWindows:NO];
        return BZDup(BZJSON(r ? @YES : @NO));
    }
    if ([c isEqualToString:@"menus"]) {
        CHECK(!bezel_menu_add("Help", "help", "App Help", NULL));
        CHECK(!bezel_menu_add("Later", "x", "X", NULL));
        NSMutableArray *titles = [NSMutableArray array];
        for (NSMenuItem *top in NSApp.mainMenu.itemArray) [titles addObject:top.submenu.title];
        CHECK([NSApp.helpMenu.title isEqualToString:@"Help"]);
        CHECK([NSApp.servicesMenu.title isEqualToString:@"Services"]);
        return BZDup(BZJSON(titles));
    }
    if ([c isEqualToString:@"menuOpts"]) {
        NSString *json = BZText(a, @"json");
        int rc = bezel_set_menu_options(json ? json.UTF8String : NULL);
        NSMutableArray *titles = [NSMutableArray array];
        for (NSMenuItem *top in NSApp.mainMenu.itemArray) [titles addObject:top.submenu.title];
        return BZDup(BZJSON(@{ @"rc" : @(rc), @"menus" : titles,
                               @"hasClose" : @((BOOL)(menu_item(@"Window", @"Close") != nil)) }));
    }
    if ([c isEqualToString:@"media"]) {
        __block NSInteger decision = -1;
        WKWebView *view = [gApp paneNamed:@"main"].webView;
        FakeOrigin *fake = [FakeOrigin new];
        if (@available(macOS 12.0, *))
            [gApp webView:view requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)fake
                initiatedByFrame:(WKFrameInfo *)fake type:WKMediaCaptureTypeMicrophone
                decisionHandler:^(WKPermissionDecision d) { decision = d; }];
        NSString *own = @"bezel://app", *mic = @"mic";
        BOOL before = BZMediaAllowed(BEZEL_MEDIA_MICROPHONE, YES, own);
        CHECK(!bezel_set_media_permissions(BEZEL_MEDIA_MICROPHONE));
        NSDictionary *r = @{
            @"headlessDenied" : @((BOOL)(decision == WKPermissionDecisionDeny)),
            @"byDefault" : @(before), mic : @(BZMediaAllowed(BEZEL_MEDIA_MICROPHONE, YES, own)),
            @"camera" : @(BZMediaAllowed(BEZEL_MEDIA_CAMERA, YES, own)),
            @"subframe" : @(BZMediaAllowed(BEZEL_MEDIA_MICROPHONE, NO, own)),
            @"remote" : @(BZMediaAllowed(BEZEL_MEDIA_MICROPHONE, YES, @"https://example.com")) };
        bezel_set_media_permissions(0);
        return BZDup(BZJSON(r));
    }
    return bezel_ipc_error("unknown test command");
}

static void page(const char *name, const char *html)
{
    CHECK(!bezel_register_asset(name, (const uint8_t *)html, strlen(html), NULL));
}

/* The whole page-side script of the "api" run. */
static const char api_js[] =
#include "desktop_api.inc"
;

/* ---- recovery: the web process is killed for real ---------------------- */

static void kill_web(int round)
{
    WKWebView *view = [gApp paneNamed:@"main"].webView;
    pid_t pid = [[view valueForKey:@"_webProcessIdentifier"] intValue];
    CHECK(pid > 0 && !kill(pid, SIGKILL));
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        NSString *want = [NSString stringWithFormat:@"main:web-process-gone:{\"recovered\":%s}", round < 4 ? "true" : "false"];
        CHECK([gSeen containsObject:want]);
        [gSeen removeAllObjects];
        [view evaluateJavaScript:@"document.title" completionHandler:^(id title, NSError *error) {
            if (round < 4) {
                CHECK([title isEqual:@"main page"]); /* reloaded and alive */
                kill_web(round + 1);
            } else {
                puts("PASS recovery: three reloads in a minute, then it stops, and the app lives");
                bezel_quit(0);
            }
        }];
    });
}

/* ---- the start handler ------------------------------------------------- */

static pthread_t gWorker;
static char *gWorkerSaw;
static _Atomic BOOL gWorkerOn;

/* Asks for the window list at once, long before there is a run loop. With
 * gWorkerOn it goes on asking, also after the loop has ended. */
static void *worker(void *unused)
{
    (void)unused;
    do {
        char *list = bezel_window_call(NULL, "list", NULL);
        if (!gWorkerSaw) gWorkerSaw = strdup(list);
        bezel_free(list);
    } while (gWorkerOn);
    for (int i = 0; i < 3; i++) { /* the app has gone: fail, do not wait */
        char *late = bezel_window_call(NULL, "list", NULL);
        if (gEnded) CHECK(late && late[0] == 1);
        if (gEnded) CHECK(bezel_restart() == -1);
        bezel_free(late);
    }
    return NULL;
}

static void join_worker(void)
{
    gWorkerOn = NO;
    pthread_join(gWorker, NULL);
    fputs("joined\n", stderr);
}

static int start_app(void *ctx)
{
    CHECK([NSThread isMainThread] && !strcmp(ctx, "ctx"));
    CHECK(!gApp.window && !gApp.webView); /* nothing is on screen yet */
    CHECK(bezel_emit_event("x", NULL) == -1);
    CHECK(bezel_restart() == -1);
    CHECK(!bezel_set_window_options("{\"width\":500,\"height\":410,\"title\":\"from start\",\"alwaysOnTop\":true}"));
    CHECK(bezel_set_window_options("{\"level\":26}") == -1 && bezel_set_window_options("{\"level\":-1}") == -1);
    bezel_set_window_handler(on_window, NULL);
    bezel_set_ipc_handler(on_ipc, NULL);
    bezel_set_capabilities(BEZEL_CAP_ALL);
    char *out = bezel_window_call("early", "open", "{\"url\":\"child.html\",\"x\":1e300,\"y\":-1e300,\"minWidth\":1e300}");
    CHECK(!out);
    out = bezel_window_call("main", "open", "{}");
    CHECK(out && out[0] == 1); /* that name is taken */
    bezel_free(out);
    CHECK(!pthread_create(&gWorker, NULL, worker, NULL));
    return 0;
}

static int refuse_start(void *ctx)
{
    if (ctx) bezel_quit(0);
    return ctx ? 0 : 7;
}

static int reopen(const char *label, const char *event, const char *json, void *ctx)
{
    (void)json; (void)ctx;
    if (strcmp(event, "closed")) return 0;
    if (!strcmp(label, "main")) { /* closing it again must not start over */
        static int times;
        CHECK(++times == 1);
        bezel_free(bezel_window_call(NULL, "destroy", NULL));
        fputs("closed once\n", stderr);
    } else if (!strcmp(label, "again")) { /* the name is free at once */
        CHECK(!bezel_window_call("again", "open", "{\"url\":\"child.html\",\"alwaysOnTop\":true}"));
    }
    return 0;
}

/* A test's lock and socket would stay in the cache directory for good. */
static const char *gTestId;
static void remove_instance(void)
{
    char dir[1024], path[1100];
    if (!confstr(_CS_DARWIN_USER_CACHE_DIR, dir, sizeof dir)) return;
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%sbz-%016zx.%s", dir, bezel__hash(gTestId), i ? "sock" : "lock");
        unlink(path);
    }
}

/* A client that says nothing, and one that talks nonsense. */
static void bother(const char *app_id)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    char dir[1024];
    CHECK(confstr(_CS_DARWIN_USER_CACHE_DIR, dir, sizeof dir));
    snprintf(addr.sun_path, sizeof addr.sun_path, "%sbz-%016zx.sock", dir, bezel__hash(app_id));
    for (int i = 0; i < 2; i++) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        CHECK(!connect(fd, (struct sockaddr *)&addr, sizeof addr));
        if (i) CHECK(write(fd, "}{\xff", 3) == 3);
        if (i) close(fd);
    }
}

static NSTask *again(NSArray *args)
{
    NSTask *t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:NSBundle.mainBundle.executablePath];
    t.arguments = args;
    t.environment = @{ @"HOME" : @"/nonexistent", @"TMPDIR" : @"/nonexistent" };
    CHECK([t launchAndReturnError:NULL]);
    return t;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        const char *mode = argc > 1 ? argv[1] : "api";
        BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
        cfg.headless = 1;
        cfg.title = "desktop test";
        gSeen = [NSMutableArray array];
        page("index.html", "<!doctype html><title>main page</title><script>window.first=bezel.window.label;window.second=new Promise(r=>bezel.on('bezel:second-instance',r))</script><div data-bezel-drag-region style='height:40px'>bar</div>");
        page("strict.html", "<!doctype html><meta http-equiv=Content-Security-Policy content=\"connect-src 'none'\"><p>strict</p>");
        page("named.html", "<!doctype html><meta http-equiv=Content-Security-Policy content=\"connect-src bezel://app\"><p>named</p>");
        page("rules.svg", "<svg xmlns='http://www.w3.org/2000/svg'/>");
        page("rules.js", "let r;try{eval('1');r='ran'}catch(e){r='refused'}postMessage(r)");
        page("app.webmanifest", "{}");
        static uint8_t icon[4096];
        NSData *dot = png(36);
        CHECK(dot.length && dot.length <= sizeof icon);
        memcpy(icon, dot.bytes, dot.length);
        CHECK(!bezel_register_asset("tray.png", icon, dot.length, NULL));
        page("child.html", "<!doctype html><title>child page</title><script>window.first=bezel.window.label</script><p>child</p>");
        bezel_set_window_handler(on_window, NULL);
        bezel_set_ipc_handler(on_ipc, NULL);

        if (!strcmp(mode, "recover")) {
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{ kill_web(1); });
            return bezel_run(&cfg, NULL, NULL, NULL, 30000);
        }
        if (!strcmp(mode, "single")) { /* argv: single <app id> */
            int first = bezel_single_instance(argv[2], argc, (const char *const *)argv);
            if (first != 1) return first == 0 ? 0 : 1;
            gTestId = argv[2];
            atexit(remove_instance);
            bother(argv[2]);
            again(@[ @"single", BZStr(argv[2]), @"--open", @"a file \"x\".txt" ]); /* before the page has loaded */
            bezel_set_capabilities(BEZEL_CAP_EVENTS);
            return bezel_run(&cfg, NULL,
                "const got = await window.second; return got.args.slice(1)",
                NULL, 20000);
        }
        if (!strcmp(mode, "takeover")) { /* a launch while the app is quitting must not be lost */
            if (argc > 3) {
                CHECK(bezel_single_instance(argv[2], argc, (const char *const *)argv) == 1);
                puts("took over");
                gTestId = argv[2];
                remove_instance();
                return 0;
            }
            CHECK(bezel_single_instance(argv[2], argc, (const char *const *)argv) == 1);
            CHECK(!bezel_run(&cfg, NULL, "1", NULL, 20000));
            CHECK(!gInstanceSource); /* listener closed on exit */
            { /* in-flight BZTakeOver after gEnded must close client, not wait on dead main queue */
                int sv[2];
                char ack;
                CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
                CHECK(write(sv[0], "{}", 2) == 2 && !shutdown(sv[0], SHUT_WR));
                BZTakeOver(sv[1]);
                CHECK(read(sv[0], &ack, 1) == 0);
                close(sv[0]);
            }
            again(@[ @"takeover", BZStr(argv[2]), @"second" ]);
            usleep(700000); /* slow to go */
            return 0;
        }
        if (!strcmp(mode, "start")) {
            atexit(join_worker);
            gWorkerOn = YES;
            bezel_set_start_handler(start_app, "ctx");
            int rc = bezel_run(&cfg, NULL,
                "const w = (o, a) => bezel.invoke('bezel.window.' + o, a), s = await w('state'), e = await w('state', {label: 'early'});"
                "return [await w('list'), s.width, s.height, s.title, s.alwaysOnTop, e.width, await bezel.invoke('who')]", NULL, 20000);
            gWorkerOn = NO;
            CHECK(!strcmp(gWorkerSaw, "[\"main\",\"early\"]")); /* it waited for the loop */
            return rc;
        }
        if (!strcmp(mode, "blob_bounds")) {
            bezel_set_capabilities(BEZEL_CAP_IPC | BEZEL_CAP_EVENTS);
            return bezel_run(&cfg, NULL,
                "await bezel.invoke('emit_unlistened');"
                "await new Promise(r => setTimeout(r, 150));"
                "const left = await bezel.invoke('waiting');"
                "if (left !== 0) throw new Error('unlistened blob left ' + left);"
                "const got = []; bezel.on('many', b => { const u = new Uint8Array(b); got.push(u[0] + 256 * u[1]); });"
                "await bezel.invoke('many_bytes');"
                "for (let i = 0; i < 500 && got.length < 1200; i++) await new Promise(r => setTimeout(r, 20));"
                "if (got.length !== 1200 || got.some((n, i) => n !== i)) throw new Error('lost or out of order: ' + got.length);"
                "return [left, got.length, await bezel.invoke('waiting')]", NULL, 20000);
        }
        if (!strcmp(mode, "unit_checks")) {
            BezelWindowConfig fcfg = BEZEL_WINDOW_CONFIG_DEFAULT;
            fcfg.headless = 1;
            fcfg.frameless = 1;
            BezelApp *fa = [[BezelApp alloc] initWithConfig:&fcfg entry:[NSURL URLWithString:@"bezel://app/index.html"] eval:nil screenshot:nil autoExitMs:0];
            WKWebView *mv = [fa newWebView:NSMakeRect(0, 0, 100, 100) label:@"main" options:nil];
            WKWebView *ov = [fa newWebView:NSMakeRect(0, 0, 100, 100) label:@"other" options:nil];
            int main_drag = 0, other_drag = 0;
            for (WKUserScript *sc in mv.configuration.userContentController.userScripts)
                if ([sc.source containsString:@"data-bezel-drag-region"]) main_drag++;
            for (WKUserScript *sc in ov.configuration.userContentController.userScripts)
                if ([sc.source containsString:@"data-bezel-drag-region"]) other_drag++;
            CHECK(main_drag == 1 && other_drag == 0);
            /* Off-main bezel_screenshot_png fails promptly when gEnded is set. */
            gEnded = NO;
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            __block int shot_rc = 0;
            NSTimeInterval t0 = NSProcessInfo.processInfo.systemUptime;
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                shot_rc = bezel_screenshot_png("/tmp/bezel-never-written.png");
                dispatch_semaphore_signal(done);
            });
            usleep(20000);
            gEnded = YES;
            CHECK(!dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)));
            CHECK(shot_rc == -1 && NSProcessInfo.processInfo.systemUptime - t0 < 1.0);
            /* Invalid UTF-8 window label must fail instead of broadcasting. */
            CHECK(bezel_emit_event_to("\xff\xfe", "ev", "1") == -1);
            CHECK(bezel_emit_bytes("\xff\xfe", "ev", "x", 1) == -1);
            /* bezel_resource_path(".") / "dir/." must not map to index.html. */
            {
                NSString *res = NSBundle.mainBundle.resourcePath;
                NSString *idx = [res stringByAppendingPathComponent:@"index.html"];
                NSString *sub = [res stringByAppendingPathComponent:@"bz_dot_test"];
                NSString *subIdx = [sub stringByAppendingPathComponent:@"index.html"];
                BOOL hadIdx = [NSFileManager.defaultManager fileExistsAtPath:idx];
                if (!hadIdx) [@"x" writeToFile:idx atomically:YES encoding:NSUTF8StringEncoding error:NULL];
                [NSFileManager.defaultManager createDirectoryAtPath:sub withIntermediateDirectories:YES attributes:nil error:NULL];
                [@"x" writeToFile:subIdx atomically:YES encoding:NSUTF8StringEncoding error:NULL];
                char *ok = bezel_resource_path("index.html");
                CHECK(ok != NULL);
                bezel_free(ok);
                CHECK(bezel_resource_path(".") == NULL);
                CHECK(bezel_resource_path("./.") == NULL);
                CHECK(bezel_resource_path("bz_dot_test/.") == NULL);
                [NSFileManager.defaultManager removeItemAtPath:sub error:NULL];
                if (!hadIdx) [NSFileManager.defaultManager removeItemAtPath:idx error:NULL];
            }
            /* BZKey and tray accelerator validation. */
            {
                NSUInteger mods = 0;
                CHECK(BZKey(@"Cmd+f1", &mods) != nil);
                CHECK(BZKey(@"Cmd+f1abc", &mods) == nil);
                CHECK(BZKey(@"Cmd+f01", &mods) == nil);
                CHECK(bezel_tray_update("{\"menu\":[{\"id\":\"a\",\"title\":\"A\",\"accelerator\":123}]}") == -1);
            }
            return 0;
        }
        if (!strcmp(mode, "tray_race")) {
            dispatch_group_t g = dispatch_group_create();
            dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
            for (int i = 0; i < 4; i++) {
                dispatch_group_async(g, q, ^{
                    for (int j = 0; j < 200; j++) {
                        NSUInteger mods = 0;
                        CHECK([BZKey(@"Cmd+Enter", &mods) length] == 1);
                        CHECK(!bezel_tray_update("{\"menu\":[{\"id\":\"a\",\"title\":\"A\",\"accelerator\":\"Cmd+Escape\"}]}"));
                    }
                });
            }
            dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
            return 0;
        }
        if (!strcmp(mode, "refuse")) {
            bezel_set_start_handler(refuse_start, NULL);
            CHECK(bezel_run(&cfg, NULL, "1", NULL, 5000) == 7);
            bezel_set_start_handler(refuse_start, "quit");
            CHECK(bezel_run(&cfg, NULL, "1", NULL, 5000) == 0);
            bezel_set_start_handler(NULL, NULL);
            return bezel_run(&cfg, NULL, "'and runs again'", NULL, 20000);
        }
        if (!strcmp(mode, "close")) {
            bezel_set_window_handler(reopen, NULL);
            bezel_set_capabilities(BEZEL_CAP_ALL);
            dispatch_async(dispatch_get_main_queue(), ^{
                [gApp setValue:@65534 forKey:@"_serial"]; /* tickets have 16 bits for it */
                CHECK(!bezel_window_call("again", "open", "{\"url\":\"child.html\"}"));
                CHECK([gApp paneNamed:@"again"].serial == 65535);
                CHECK(!bezel_window_call("again", "destroy", NULL));
                CHECK([gApp paneNamed:@"again"].serial == 2); /* 1 is the main window's */
                CHECK([gApp paneNamed:@"again"]->onTop);
                /* nothing of a closed window may stay in memory */
                __weak BezelPane *pane;
                __weak WKWebView *view;
                __weak NSWindow *window;
                @autoreleasepool {
                    CHECK(!bezel_window_call("gone", "open", "{\"url\":\"child.html\",\"vibrancy\":true,\"fileDrops\":true}"));
                    pane = [gApp paneNamed:@"gone"];
                    view = pane.webView;
                    window = pane.window;
                    CHECK(pane && view && window);
                }
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_main_queue(), ^{
                    CHECK(!bezel_window_call("gone", "destroy", NULL));
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
                        CHECK(!pane && !view && !window);
                    });
                });
            });
            return bezel_run(&cfg, NULL, "await new Promise(r => setTimeout(r, 2500)); bezel.invoke('bezel.window.close'); await new Promise(r => setTimeout(r, 5000))", NULL, 10000);
        }
        if (!strcmp(mode, "many")) /* large replies must not pile up */
            return bezel_run(&cfg, NULL,
                "const all = async n => { for (let i = 0; i < n; i++) if ((await bezel.invoke('big', { n: 262144, later: i % 2 === 1 })).length < 1000) throw new Error('short'); };"
                "await all(500); const a = await bezel.invoke('footprints'); await all(10000);"
                "const left = await bezel.invoke('waiting'), b = await bezel.invoke('footprints');"
                "if (left || b[0] - a[0] > 16) throw new Error('left ' + left + ', MB ' + a + ' then ' + b);"
                "return [a, b].map(x => x.map(Math.round))", NULL, 120000);
        if (!strncmp(mode, "logout", 6)) { /* what loginwindow sends; logout-tidy: quits a little later, logout-never: does not */
            if (mode[6]) bezel_set_window_handler(!strcmp(mode, "logout-tidy") ? tidy_first : never_quits, NULL);
            if (!strcmp(mode, "logout-tidy")) atexit(said_goodbye);
            /* from a timer: inside a block of the main queue, that queue would stand still while macOS waits */
            [NSTimer scheduledTimerWithTimeInterval:1 repeats:NO block:^(NSTimer *timer) {
                NSAppleEventDescriptor *quit = [NSAppleEventDescriptor
                    appleEventWithEventClass:kCoreEventClass eventID:kAEQuitApplication
                            targetDescriptor:NSAppleEventDescriptor.currentProcessDescriptor
                                    returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
                [quit setAttributeDescriptor:[NSAppleEventDescriptor descriptorWithTypeCode:kAEReallyLogOut]
                                  forKeyword:kAEQuitReason];
                [quit sendEventWithOptions:NSAppleEventSendNoReply timeout:1 error:NULL];
            }];
            bezel_run(&cfg, NULL, NULL, NULL, 8000);
            puts("still here");
            return 0;
        }
        if (!strcmp(mode, "restarts")) { /* argv: restarts <log>. The page asks every time */
            FILE *log = fopen(argv[2], "a");
            fprintf(log, "%d", fcntl(77, F_GETFD) >= 0); /* a file the first one left open */
            fclose(log);
            CHECK(dup2(1, 77) == 77);
            bezel_set_capabilities(BEZEL_CAP_RESTART);
            return bezel_run(&cfg, NULL, "await bezel.invoke('bezel.app.restart'); await new Promise(r => setTimeout(r, 5000))", NULL, 10000);
        }
        if (!strcmp(mode, "restart")) { /* argv: restart <marker file> */
            if (access(argv[2], F_OK)) {
                CHECK([@"1" writeToFile:BZStr(argv[2]) atomically:YES encoding:NSUTF8StringEncoding error:NULL]);
                bezel_set_capabilities(BEZEL_CAP_RESTART);
                CHECK(bezel_restart() == -1); /* not before bezel_run */
                return bezel_run(&cfg, NULL,
                    "bezel.invoke('bezel.app.restart'); await new Promise(r => setTimeout(r, 5000))", NULL, 10000);
            }
            puts("restarted");
            return 0;
        }

        CHECK(bezel_set_window_options("[1]") == -1);
        CHECK(!bezel_set_window_options("{\"x\":40,\"y\":60,\"minWidth\":300,\"minHeight\":200,"
            "\"theme\":\"dark\",\"titleBar\":\"overlay\",\"title\":\"main\"}"));
        bezel_set_capabilities(BEZEL_CAP_ALL);
        CHECK(!bezel_set_window_capabilities("display-*",
            BEZEL_CAP_WINDOW_CONTROL | BEZEL_CAP_EVENTS | BEZEL_CAP_IPC | BEZEL_CAP_DIALOG_OPEN));
        CHECK(!bezel_set_window_capabilities("stubborn", BEZEL_CAP_WINDOW_CONTROL));
        CHECK(bezel_set_window_capabilities("a*b", 1) == -1);
        CHECK(!bezel_menu_add("File", "new", "New Terminal", "CmdOrCtrl+T"));
        CHECK(!bezel_menu_add("App", "settings", "Settings\xE2\x80\xA6", "CmdOrCtrl+,"));
        CHECK(!bezel_menu_add("Window", "next", "Next", "Ctrl+Alt+Right"));
        CHECK(bezel_menu_add("File", "bad", "Bad", "Hyper+T") == -1);
        CHECK(bezel_menu_add("File", "bad", "Bad", "T+Cmd") == -1);
        CHECK(bezel_ipc_resolve(0, "1") == -1);
        CHECK(bezel_ipc_resolve(1, "{") == -1);
        CHECK(!bezel_ipc_defer()); /* no call in hand */
        char *early = bezel_window_call(NULL, "state", NULL);
        CHECK(early && early[0] == 1); /* not running yet */
        bezel_free(early);
        return bezel_run(&cfg, NULL, api_js, NULL, 60000);
    }
}
