// Gives the main display its smallest mode of at least the size asked for, until
// the login session ends:
//   clang -framework ApplicationServices display.c -o display && ./display 1920 1080
#include <ApplicationServices/ApplicationServices.h>

int main(int argc, char** argv)
{
    const size_t width = argc > 1 ? strtoul(argv[1], NULL, 10) : 0, height = argc > 2 ? strtoul(argv[2], NULL, 10) : 0;
    if (width == 0 || height == 0)
    {
        fprintf(stderr, "usage: display <width> <height>\n");
        return 2;
    }
    const CGDirectDisplayID screen = CGMainDisplayID();
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(screen, NULL);
    CGDisplayModeRef best = NULL;
    for (CFIndex i = 0; modes != NULL && i < CFArrayGetCount(modes); ++i)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef) CFArrayGetValueAtIndex(modes, i);
        const size_t w = CGDisplayModeGetWidth(mode), h = CGDisplayModeGetHeight(mode);
        if (w >= width && h >= height && (best == NULL || w * h < CGDisplayModeGetWidth(best) * CGDisplayModeGetHeight(best)))
            best = mode;
    }
    CGDisplayConfigRef change;
    if (best == NULL || CGBeginDisplayConfiguration(&change) != kCGErrorSuccess
        || CGConfigureDisplayWithDisplayMode(change, screen, best, NULL) != kCGErrorSuccess
        || CGCompleteDisplayConfiguration(change, kCGConfigureForSession) != kCGErrorSuccess)
    {
        fprintf(stderr, "error: the main display has no mode of %zux%zu or more, or refused it\n", width, height);
        return 1;
    }
    const CGRect bounds = CGDisplayBounds(screen);
    printf("main display: %.0fx%.0f\n", bounds.size.width, bounds.size.height);
    return bounds.size.width >= width && bounds.size.height >= height ? 0 : 1;
}
