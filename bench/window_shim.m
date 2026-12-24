// SPDX-License-Identifier: Apache-2.0
// window_shim.dylib - loaded into both apps by window_probe so that a launch
// can be timed without showing anything. The app binaries are not modified.
// Every window is made fully transparent and click-through just before it is
// ordered in, and the app stays an accessory: no Dock icon, no menu bar, no
// activation. The window server still lists the window as on screen, so the
// launch path up to that point is the app's own.
// With BEZEL_SHIM_PIXELS the window is instead kept far outside every display at
// its normal opacity, and its real pixels are read back: "pixels" is when page
// content was first drawn, and each "bg_rrggbb" is a change of the page's colour.
// Reports "name milliseconds" lines (CLOCK_UPTIME_RAW) on fd BEZEL_SHIM_FD.
// clang -dynamiclib -O2 -fobjc-arc -framework Cocoa -framework WebKit -o window_shim.dylib window_shim.m
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <dlfcn.h>
#import <objc/runtime.h>
#include <time.h>

static int gFd = -1;

static double now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }

static void mark_at(const char *name, double ms) {
    char line[128];
    int n = snprintf(line, sizeof line, "%s %.3f\n", name, ms);
    if (gFd >= 0) (void)!write(gFd, line, (size_t)n);
}

static void mark_once(const char *name, BOOL *done) {
    if (!*done) { *done = YES; mark_at(name, now_ms()); }
}

static IMP swap(Class cls, SEL sel, id block) {
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) { fprintf(stderr, "window_shim: no %s\n", sel_getName(sel)); abort(); }
    IMP old = method_getImplementation(m), imp = imp_implementationWithBlock(block);
    // Add to this class first, so an inherited method is not changed for everyone.
    if (!class_addMethod(cls, sel, imp, method_getTypeEncoding(m))) method_setImplementation(m, imp);
    return old;
}

static IMP gSetAlpha;
static BOOL gOrdered, gPixels;
static const CGFloat gAway = -30000;

static void hide(NSWindow *w) {
    if (gPixels) { // setFrameOrigin: is swizzled to stay away
        [w setFrameOrigin:NSMakePoint(gAway, gAway)];
        w.ignoresMouseEvents = YES;
        return;
    }
    ((void (*)(id, SEL, CGFloat))gSetAlpha)(w, @selector(setAlphaValue:), 0);
    w.ignoresMouseEvents = YES;
}

static WKWebView *find_page(NSView *v) {
    if ([v isKindOfClass:WKWebView.class]) return (WKWebView *)v;
    for (NSView *child in v.subviews) {
        WKWebView *found = find_page(child);
        if (found) return found;
    }
    return nil;
}

// Reads the window back until the shim's owner has seen enough.
static void watch_pixels(CGWindowID window) {
    CGImageRef (*grab)(CGRect, uint32_t, CGWindowID, uint32_t) = (CGImageRef (*)(CGRect, uint32_t, CGWindowID, uint32_t))dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    enum { W = 100, H = 80 };
    static unsigned char px[H][W][4];
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(px, W, H, 8, W * 4, srgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    double end = now_ms() + 2200;
    char last[16] = "";
    BOOL drawn = NO;
    if (!grab) { mark_at("no_capture", now_ms()); return; }
    while (now_ms() < end) {
        double at = now_ms();
        CGImageRef image = grab(CGRectNull, kCGWindowListOptionIncludingWindow, window, kCGWindowImageBoundsIgnoreFraming | kCGWindowImageNominalResolution);
        if (!image) { usleep(500); continue; }
        CGContextClearRect(ctx, CGRectMake(0, 0, W, H));
        CGContextDrawImage(ctx, CGRectMake(0, 0, W, H), image);
        CGImageRelease(image);
        unsigned char *bg = px[H - 8][8]; // bottom left of the page, clear of the corner
        char name[16];
        int content = 0;
        snprintf(name, sizeof name, "bg_%02x%02x%02x%02x", bg[0], bg[1], bg[2], bg[3]);
        if (strcmp(name, last)) { strcpy(last, name); mark_at(name, at); }
        for (int y = H / 5; y < H - 8; y++)
            for (int x = 8; x < W - 8; x++)
                content += abs(px[y][x][0] - bg[0]) + abs(px[y][x][1] - bg[1]) + abs(px[y][x][2] - bg[2]) > 150;
        if (!drawn && content > 5) { drawn = YES; mark_at("pixels", at); }
        usleep(500);
    }
    CGContextRelease(ctx);
    CGColorSpaceRelease(srgb);
}

// First contentful paint, as the page itself recorded it.
static void ask_paint(int tries) {
    WKWebView *page = nil;
    for (NSWindow *w in NSApp.windows) if ((page = find_page(w.contentView))) break;
    void (^again)(void) = ^{
        if (tries > 0)
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ ask_paint(tries - 1); });
        else mark_at("no_paint", now_ms());
    };
    if (!page) { again(); return; }
    [page evaluateJavaScript:@"(()=>{const p=performance.getEntriesByName('first-contentful-paint')[0];"
                              "return p?Date.now()-(performance.timeOrigin+p.startTime):-1})()"
           completionHandler:^(id age, NSError *error) {
        if (error || ![age isKindOfClass:NSNumber.class] || [age doubleValue] < 0) again();
        else {
            NSResponder *focus = page.window.firstResponder; // typing goes to the page
            if ([focus isKindOfClass:NSView.class] && [(NSView *)focus isDescendantOf:page]) mark_at("page_focus", now_ms());
            mark_at("paint", now_ms() - [age doubleValue]);
        }
    }];
}

__attribute__((constructor)) static void shim_start(void) {
    const char *fd = getenv("BEZEL_SHIM_FD");
    if (!fd) return;
    gFd = atoi(fd);
    fcntl(gFd, F_SETFD, FD_CLOEXEC);
    unsetenv("BEZEL_SHIM_FD");
    unsetenv("DYLD_INSERT_LIBRARIES"); // not for children

    Class win = NSWindow.class, app = NSApplication.class;
    gPixels = getenv("BEZEL_SHIM_PIXELS") != NULL;
    if (gPixels) {
        __block IMP origin = swap(win, @selector(setFrameOrigin:), ^(NSWindow *w, NSPoint p) {
            ((void (*)(id, SEL, NSPoint))origin)(w, @selector(setFrameOrigin:), NSMakePoint(gAway, gAway));
        });
        __block IMP frame = swap(win, @selector(setFrame:display:), ^(NSWindow *w, NSRect r, BOOL d) {
            r.origin = NSMakePoint(gAway, gAway);
            ((void (*)(id, SEL, NSRect, BOOL))frame)(w, @selector(setFrame:display:), r, d);
        });
        swap(win, @selector(center), ^(NSWindow *w) {});
        swap(win, @selector(constrainFrameRect:toScreen:), ^NSRect(NSWindow *w, NSRect r, NSScreen *s) { return r; });
        swap(win, @selector(screen), ^NSScreen *(NSWindow *w) { return NSScreen.screens.firstObject; });
        // Off every display macOS calls the window hidden; WebKit must still draw.
        SEL detect = NSSelectorFromString(@"_setWindowOcclusionDetectionEnabled:");
        SEL make = @selector(initWithFrame:configuration:);
        __block IMP web = swap(WKWebView.class, make, ^id(WKWebView *x, CGRect r, id conf) {
            id w = ((id (*)(id, SEL, CGRect, id))web)(x, make, r, conf);
            ((void (*)(id, SEL, BOOL))[w methodForSelector:detect])(w, detect, NO);
            return w;
        });
    }
    if (!gPixels) gSetAlpha = swap(win, @selector(setAlphaValue:), ^(NSWindow *w, CGFloat a) { hide(w); });
    SEL order[] = { @selector(makeKeyAndOrderFront:), @selector(orderFront:), @selector(orderBack:), @selector(orderFrontRegardless) };
    for (int i = 0; i < 4; i++) {
        SEL sel = order[i];
        // orderFrontRegardless passes no sender: never retain what may be garbage.
        __block IMP old = swap(win, sel, ^(NSWindow *w, __unsafe_unretained id sender) {
            BOOL first = !gOrdered;
            gOrdered = YES;
            hide(w);
            if (first) mark_at("order", now_ms());
            ((void (*)(id, SEL, id))old)(w, sel, sender);
            if (first) mark_at("ordered", now_ms());
            if (first && gPixels) {
                CGWindowID number = (CGWindowID)w.windowNumber;
                dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{ watch_pixels(number); });
            }
        });
    }
    __block IMP orderWindow = swap(win, @selector(orderWindow:relativeTo:), ^(NSWindow *w, NSInteger place, NSInteger other) {
        if (place != NSWindowOut) hide(w);
        ((void (*)(id, SEL, NSInteger, NSInteger))orderWindow)(w, @selector(orderWindow:relativeTo:), place, other);
    });
    __block IMP policy = swap(app, @selector(setActivationPolicy:), ^BOOL(NSApplication *a, NSApplicationActivationPolicy p) {
        if (p == NSApplicationActivationPolicyRegular) p = NSApplicationActivationPolicyAccessory;
        return ((BOOL (*)(id, SEL, NSInteger))policy)(a, @selector(setActivationPolicy:), p);
    });
    swap(app, @selector(activateIgnoringOtherApps:), ^(NSApplication *a, BOOL force) {});
    if ([app instancesRespondToSelector:@selector(activate)]) swap(app, @selector(activate), ^(NSApplication *a) {});
    swap(NSRunningApplication.class, @selector(activateWithOptions:), ^BOOL(id a, NSUInteger o) { return NO; });

    if (getenv("BEZEL_SHIM_TRACE")) { // the order of a launch
        static BOOL a, b, c, d, e, f, g;
        __block IMP fin = swap(app, @selector(finishLaunching), ^(NSApplication *x) {
            mark_once("finishLaunching", &a);
            ((void (*)(id, SEL))fin)(x, @selector(finishLaunching));
            mark_once("finishedLaunching", &b);
        });
        __block IMP init = swap(win, @selector(initWithContentRect:styleMask:backing:defer:), ^id(NSWindow *x, NSRect r, NSUInteger m, NSUInteger k, BOOL df) {
            mark_once("window_init", &c);
            id w = ((id (*)(id, SEL, NSRect, NSUInteger, NSUInteger, BOOL))init)(x, @selector(initWithContentRect:styleMask:backing:defer:), r, m, k, df);
            mark_once("window_made", &d);
            return w;
        });
        __block IMP web = swap(WKWebView.class, @selector(initWithFrame:configuration:), ^id(WKWebView *x, CGRect r, id conf) {
            mark_once("webview_init", &e);
            id w = ((id (*)(id, SEL, CGRect, id))web)(x, @selector(initWithFrame:configuration:), r, conf);
            mark_once("webview_made", &f);
            return w;
        });
        __block IMP load = swap(WKWebView.class, @selector(loadRequest:), ^id(WKWebView *x, id req) {
            mark_once("load", &g);
            return ((id (*)(id, SEL, id))load)(x, @selector(loadRequest:), req);
        });
    }
    mark_at("shim", now_ms());
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{ ask_paint(40); });
}
