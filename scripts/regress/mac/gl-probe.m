#import <AppKit/AppKit.h>
#import <OpenGL/gl3.h>
static void attempt(const char* name, BOOL accelerated, NSOpenGLPixelFormatAttribute profile)
{
    NSOpenGLPixelFormatAttribute wanted[16] = { NSOpenGLPFADoubleBuffer, NSOpenGLPFAOpenGLProfile, profile,
        NSOpenGLPFAColorSize, 32, NSOpenGLPFAMultisample, 1, NSOpenGLPFASampleBuffers, 1, NSOpenGLPFASamples, 1, 0 };
    if (accelerated) wanted[11] = NSOpenGLPFAAccelerated;
    NSOpenGLPixelFormat* format = [[NSOpenGLPixelFormat alloc] initWithAttributes:wanted];
    if (format == nil) { printf("%s: no format\n", name); return; }
    NSOpenGLContext* context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    [context makeCurrentContext];
    const char* source = "#version 150 core\nout vec4 c; void main() { c = vec4(1.0); }";
    GLuint shader = glCreateShader(GL_FRAGMENT_SHADER); GLint ok = 0;
    glShaderSource(shader, 1, &source, NULL); glCompileShader(shader); glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    printf("%s: %s, %s, shader %s\n", name, glGetString(GL_RENDERER), glGetString(GL_VERSION), ok ? "ok" : "refused");
    [NSOpenGLContext clearCurrentContext];
}
int main(void)
{
    @autoreleasepool
    {
        [NSApplication sharedApplication];
        attempt("accelerated 3.2", YES, NSOpenGLProfileVersion3_2Core);
        attempt("any 3.2", NO, NSOpenGLProfileVersion3_2Core);
        attempt("any 4.1", NO, NSOpenGLProfileVersion4_1Core);
    }
    return 0;
}
