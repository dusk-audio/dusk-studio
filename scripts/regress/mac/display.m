// Gives this Mac's desktop at least the size asked for, in points:
//   clang -fobjc-arc -framework AppKit display.m -o display && ./display 1920 1200
// It takes the smallest such mode of the main display. Where there is none, as on
// GitHub's machines, it adds a virtual display of that size, makes it the main one
// and stays, because the display goes when it ends. It prints "ready" once the
// desktop is there.
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

// CoreGraphics has these classes but no header for them.
@interface CGVirtualDisplayMode : NSObject
- (instancetype)initWithWidth:(NSUInteger)width height:(NSUInteger)height refreshRate:(CGFloat)rate;
@end
@interface CGVirtualDisplaySettings : NSObject
@property(nonatomic) unsigned int hiDPI;
@property(retain, nonatomic) NSArray* modes;
@end
@interface CGVirtualDisplayDescriptor : NSObject
@property(retain, nonatomic) dispatch_queue_t queue;
@property(retain, nonatomic) NSString* name;
@property(nonatomic) CGPoint whitePoint, redPrimary, greenPrimary, bluePrimary;
@property(nonatomic) unsigned int maxPixelsWide, maxPixelsHigh, vendorID, productID, serialNum;
@property(nonatomic) CGSize sizeInMillimeters;
@end
@interface CGVirtualDisplay : NSObject
@property(readonly, nonatomic) unsigned int displayID;
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor*)descriptor;
- (BOOL)applySettings:(CGVirtualDisplaySettings*)settings;
@end

static BOOL useMode(size_t width, size_t height)
{
    const CGDirectDisplayID screen = CGMainDisplayID();
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(screen, NULL);
    CGDisplayModeRef best = NULL;
    for (CFIndex i = 0; modes != NULL && i < CFArrayGetCount(modes); ++i)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef) CFArrayGetValueAtIndex(modes, i);
        const size_t w = CGDisplayModeGetWidth(mode), h = CGDisplayModeGetHeight(mode);
        printf("mode %zux%zu\n", w, h);
        if (w >= width && h >= height && (best == NULL || w * h < CGDisplayModeGetWidth(best) * CGDisplayModeGetHeight(best)))
            best = mode;
    }
    CGDisplayConfigRef change;
    BOOL done = best != NULL && CGBeginDisplayConfiguration(&change) == kCGErrorSuccess;
    if (done)
    {
        CGConfigureDisplayWithDisplayMode(change, screen, best, NULL);
        done = CGCompleteDisplayConfiguration(change, kCGConfigureForSession) == kCGErrorSuccess;
    }
    if (modes != NULL) CFRelease(modes);
    return done;
}

static CGVirtualDisplay* addDisplay(size_t width, size_t height)
{
    CGVirtualDisplayDescriptor* descriptor = [[NSClassFromString(@"CGVirtualDisplayDescriptor") alloc] init];
    descriptor.queue = dispatch_get_main_queue();
    descriptor.name = @"Dusk test display";
    descriptor.whitePoint = CGPointMake(0.3125, 0.3291);
    descriptor.redPrimary = CGPointMake(0.6797, 0.3203);
    descriptor.greenPrimary = CGPointMake(0.2559, 0.6983);
    descriptor.bluePrimary = CGPointMake(0.1494, 0.0557);
    descriptor.maxPixelsWide = (unsigned int) width;
    descriptor.maxPixelsHigh = (unsigned int) height;
    descriptor.sizeInMillimeters = CGSizeMake(width * 25.4 / 96.0, height * 25.4 / 96.0);
    descriptor.vendorID = 0x6475;
    descriptor.productID = 1;
    descriptor.serialNum = 1;
    CGVirtualDisplaySettings* settings = [[NSClassFromString(@"CGVirtualDisplaySettings") alloc] init];
    settings.modes = @[ [[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:width height:height refreshRate:60] ];
    CGVirtualDisplay* display = [[NSClassFromString(@"CGVirtualDisplay") alloc] initWithDescriptor:descriptor];
    return [display applySettings:settings] ? display : nil;
}

static BOOL makeMain(CGDirectDisplayID display, CGDirectDisplayID before, size_t width)
{
    CGDisplayConfigRef change;
    if (CGBeginDisplayConfiguration(&change) != kCGErrorSuccess) return NO;
    CGConfigureDisplayOrigin(change, display, 0, 0);
    CGConfigureDisplayOrigin(change, before, (int32_t) width, 0);
    return CGCompleteDisplayConfiguration(change, kCGConfigureForSession) == kCGErrorSuccess;
}

int main(int argc, char** argv)
{
    @autoreleasepool
    {
        setvbuf(stdout, NULL, _IOLBF, 0);
        const size_t width = argc > 1 ? strtoul(argv[1], NULL, 10) : 0, height = argc > 2 ? strtoul(argv[2], NULL, 10) : 0;
        if (width == 0 || height == 0)
        {
            fprintf(stderr, "usage: display <width> <height>\n");
            return 2;
        }
        [NSApplication sharedApplication];
        const CGDirectDisplayID before = CGMainDisplayID();
        CGVirtualDisplay* added = nil;
        if (! useMode(width, height))
        {
            added = addDisplay(width, height);
            if (added == nil)
            {
                fprintf(stderr, "error: this Mac took no virtual display\n");
                return 1;
            }
            // The window server lists a new display a moment after it was made.
            for (int i = 0; i < 100 && ! CGDisplayIsActive(added.displayID); ++i)
                [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
            if (! makeMain(added.displayID, before, width))
            {
                fprintf(stderr, "error: the virtual display did not become the main one\n");
                return 1;
            }
            [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.0]];
        }
        const CGRect bounds = CGDisplayBounds(CGMainDisplayID());
        printf("main display %u, %.0fx%.0f\n", CGMainDisplayID(), bounds.size.width, bounds.size.height);
        if (bounds.size.width < width || bounds.size.height < height) return 1;
        printf("ready\n");
        if (added != nil) [NSRunLoop.mainRunLoop run];
    }
    return 0;
}
