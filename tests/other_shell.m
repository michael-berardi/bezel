// SPDX-License-Identifier: Apache-2.0
// Stands in for the shell an app moves away from, in tests/origin.sh: a plain
// WKWebView app, no Bezel code, serving one page at tauri://localhost with the
// bundle's own persistent store. The page saves a value in localStorage and one
// in IndexedDB. Only run it under bench/window_probe: on its own it opens a
// real window.
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

static NSString *const page = @"<!doctype html><body style='font:20vw system-ui'>old<script>"
    "localStorage.setItem('theme','kept-' + location.host);"
    "const r=indexedDB.open('app',1);"
    "r.onupgradeneeded=()=>r.result.createObjectStore('s');"
    "r.onsuccess=()=>r.result.transaction('s','readwrite').objectStore('s').put({windows:[1,2]},'layout');"
    "</script>";

@interface Handler : NSObject <WKURLSchemeHandler>
@end
@implementation Handler
- (void)webView:(WKWebView *)view startURLSchemeTask:(id<WKURLSchemeTask>)task
{
    NSData *body = [page dataUsingEncoding:NSUTF8StringEncoding];
    [task didReceiveResponse:[[NSHTTPURLResponse alloc]
        initWithURL:task.request.URL statusCode:200 HTTPVersion:@"HTTP/1.1"
       headerFields:@{ @"Content-Type" : @"text/html; charset=utf-8" }]];
    [task didReceiveData:body];
    [task didFinish];
}
- (void)webView:(WKWebView *)view stopURLSchemeTask:(id<WKURLSchemeTask>)task
{
}
@end

int main(void)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
            styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        WKWebViewConfiguration *conf = [WKWebViewConfiguration new];
        [conf setURLSchemeHandler:[Handler new] forURLScheme:@"tauri"];
        WKWebView *view = [[WKWebView alloc] initWithFrame:w.contentView.bounds configuration:conf];
        [w.contentView addSubview:view];
        [view loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"tauri://localhost/index.html"]]];
        [w makeKeyAndOrderFront:nil];
        [NSApp run];
    }
    return 0;
}
