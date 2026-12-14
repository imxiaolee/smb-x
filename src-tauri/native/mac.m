#import <AppKit/AppKit.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

extern const char *promise_retain(const void *, size_t, bool *);
extern void promise_release(const void *);
extern bool promise_write(const void *, size_t, const char *);

char *mac_pick(void) {
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.canCreateDirectories = YES;
    panel.allowsMultipleSelection = NO;
    if ([panel runModal] != NSModalResponseOK || !panel.URL.isFileURL) return NULL;
    return strdup(panel.URL.path.UTF8String);
}
void mac_free(char *path) { free(path); }

@interface SMBPromise : NSObject <NSFilePromiseProviderDelegate, NSDraggingSource>
@property(nonatomic) const void *context;
@property(nonatomic) size_t index;
@property(nonatomic, copy) NSString *name;
@end

@implementation SMBPromise
- (void)dealloc { if (_context) promise_release(_context); }
- (NSString *)filePromiseProvider:(NSFilePromiseProvider *)provider fileNameForType:(NSString *)type {
    return self.name;
}
- (NSOperationQueue *)operationQueueForFilePromiseProvider:(NSFilePromiseProvider *)provider {
    static NSOperationQueue *queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        queue = [NSOperationQueue new];
        queue.maxConcurrentOperationCount = 2;
    });
    return queue;
}
- (void)filePromiseProvider:(NSFilePromiseProvider *)provider writePromiseToURL:(NSURL *)url
          completionHandler:(void (^)(NSError *))completionHandler {
    BOOL ok = url.isFileURL && promise_write(self.context, self.index, url.path.UTF8String);
    completionHandler(ok ? nil : [NSError errorWithDomain:NSCocoaErrorDomain code:NSFileWriteUnknownError userInfo:@{NSURLErrorKey:url}]);
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)session sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    return context == NSDraggingContextOutsideApplication ? NSDragOperationCopy : NSDragOperationNone;
}
@end

bool mac_drag(const void *ctx, size_t count) {
    NSWindow *window = NSApp.keyWindow;
    NSView *view = window.contentView;
    if (!view || !(NSEvent.pressedMouseButtons & 1)) return false;
    NSPoint cursor = window.mouseLocationOutsideOfEventStream;
    NSEvent *event = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDragged location:cursor
        modifierFlags:NSEvent.modifierFlags timestamp:NSProcessInfo.processInfo.systemUptime
        windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
    NSPoint point = [view convertPoint:cursor fromView:nil];
    NSMutableArray *items = [NSMutableArray array];
    SMBPromise *source = nil;
    for (size_t i = 0; i < count; ++i) {
        bool dir = false;
        SMBPromise *delegate = [SMBPromise new];
        delegate.name = [NSString stringWithUTF8String:promise_retain(ctx, i, &dir)];
        delegate.context = ctx;
        delegate.index = i;
        if (!source) source = delegate;
        NSFilePromiseProvider *provider = [[NSFilePromiseProvider alloc]
            initWithFileType:dir ? @"public.folder" : @"public.data" delegate:delegate];
        // NSFilePromiseProvider holds its delegate weakly.
        provider.userInfo = delegate;
        NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:provider];
        NSImage *icon = [NSImage imageNamed:dir ? NSImageNameFolder : NSImageNameMultipleDocuments];
        [item setDraggingFrame:NSMakeRect(point.x - 16, point.y - 16, 32, 32) contents:icon];
        [items addObject:item];
    }
    NSDraggingSession *session = [view beginDraggingSessionWithItems:items event:event source:source];
    session.draggingFormation = NSDraggingFormationStack;
    return session != nil;
}
