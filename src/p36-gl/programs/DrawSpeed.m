/*
 * DrawSpeed, for tests/p36/speed.sh: makes three drawings on the desktop of Mac OS X 10.5 and times them with the guest's clock.
 *
 *   window  a window of 400 x 300 points with a title bar and a shadow is moved over the desktop's picture. The next move is made
 *           when the window server says that the screen has changed where the window went: a count is a move that was shown
 *   image   Core Image: a Gaussian blur and a turn of the hue, both others each time, of a picture of 512 x 384, drawn into an
 *           OpenGL window of that size
 *   scene   OpenGL: 12 turning tori of 1536 triangles each, lit, with a texture, in a window of 640 x 480 with a depth buffer
 * and, only when they are named, for what limits the speed:
 *   small   the scene in a window of 160 x 120: the same corners, a sixteenth of the pixels
 *   empty   the scene's window, only cleared
 *   cpu     the image with Core Image told to use the processor (kCIContextUseSoftwareRenderer)
 *
 * usage: DrawSpeed <seconds> [<drawing> ...]
 * Each drawing goes on for <seconds>, at least three times. The system chooses OpenGL's renderer; its name is printed. At the end of
 * a drawing one certain step of it stays on the screen: "hold <drawing> <x> <y> <width> <height>" says where, from the top left of the
 * screen, and it goes away when a line comes on the standard input. The picture is taken from outside, as the screen has it;
 * whether glReadPixels gives the same is tests/p36/ReadBack's to say.
 *
 * "begin <drawing>", "drawn <drawing>", then "end <drawing> <times> <seconds> <own> <window server> <kernel>": the time from the
 * first to the last, and the processor seconds this program, the window server and the kernel's threads had in it.
 */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/gl.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>

enum { LEAST = 3, WARM = 3, CERTAIN = 7 };
static double seconds;

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec / 1e6;
}

static double own(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_stime.tv_sec + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

/* the processor seconds the window server and the kernel's threads have had, by ps */
static void others(double *t)
{
    static const char *const name[2] = { "WindowServer", "kernel_task" };
    FILE *f = popen("ps axc -o time,command", "r");
    char line[256];
    int minutes, i;
    double s;

    while (fgets(line, sizeof line, f))
        for (i = 0; i < 2; i++)
            if (strstr(line, name[i]) && sscanf(line, "%d:%lf", &minutes, &s) == 2)
                t[i] = minutes * 60 + s;
    pclose(f);
}

static void die(NSString *why)
{
    printf("error %s\n", [why UTF8String]);
    exit(1);
}

/* step(i) makes the drawing number i; finish waits until all of them are done */
static void timed(const char *name, void (*step)(int), void (*finish)(void))
{
    double a[2] = { 0, 0 }, b[2] = { 0, 0 }, from, used, t;
    int n = 0;

    /* the first ones make textures and programs, on the Mac too: they are not counted */
    alarm(120);
    for (; n < WARM; n++)
        step(n);
    n = 0;
    finish();
    others(a);
    printf("begin %s\n", name);
    used = own();
    from = now();
    do {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        alarm(120);
        step(WARM + n++);
        [pool release];
    } while (n < LEAST || now() - from < seconds);
    finish();
    t = now() - from;
    used = own() - used;
    alarm(0);
    printf("drawn %s\n", name);
    others(b);
    printf("end %s %d %.4f %.2f %.2f %.2f\n", name, n, t, used, b[0] - a[0], b[1] - a[1]);
}

static void hold(const char *name, NSWindow *w)
{
    NSRect r = [w frame];
    char line[8];

    r = [w contentRectForFrameRect:r];
    printf("hold %s %d %d %d %d\n", name, (int)NSMinX(r), (int)(CGDisplayBounds(CGMainDisplayID()).size.height - NSMaxY(r)),
        (int)NSWidth(r), (int)NSHeight(r));
    alarm(60);
    fgets(line, sizeof line, stdin);
    alarm(0);
    [w orderOut:nil];
}

static NSWindow *open_window(NSRect r, int style, Class view)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:r styleMask:style backing:NSBackingStoreBuffered defer:NO];
    [w setTitle:@"DrawSpeed"];
    [w setLevel:NSFloatingWindowLevel];
    [w setContentView:[[[view alloc] initWithFrame:r] autorelease]];
    [w orderFrontRegardless];
    [w display];
    return w;
}

/* the same picture each time: colours that run into each other, with discs on them */
static void pattern(CGContextRef c, int w, int h)
{
    int i;
    for (i = 0; i < 64; i++) {
        CGContextSetRGBFillColor(c, i / 63.0, 0.5, 1 - i / 63.0, 1);
        CGContextFillRect(c, CGRectMake(i * w / 64, 0, w / 64 + 1, h));
    }
    for (i = 0; i < 40; i++) {
        CGContextSetRGBFillColor(c, i % 2, i % 3 / 2.0, i % 5 / 4.0, 0.8);
        CGContextFillEllipseInRect(c, CGRectMake(i * 97 % w - 20, i * 61 % h - 20, 30 + i % 7 * 6, 30 + i % 7 * 6));
    }
}

/* ---- window */
@interface PatternView : NSView
@end
@implementation PatternView
- (void)drawRect:(NSRect)r
{
    pattern([[NSGraphicsContext currentContext] graphicsPort], [self bounds].size.width, [self bounds].size.height);
}
@end

static NSWindow *moved;
static CGPoint middle;          /* of the place the window goes to, from the top left of the screen */
static bool shown;

static void changed(CGRectCount n, const CGRect *r, void *unused)
{
    while (n--)
        shown |= CGRectContainsPoint(r[n], middle);
}

static void scrolled(CGScreenUpdateMoveDelta by, size_t n, const CGRect *r, void *unused)
{
    changed(n, r, unused);
}

static void move(int i)
{
    int x = i * 12 % 960, y = i * 7 % 560;
    NSPoint to = NSMakePoint(60 + (x < 480 ? x : 960 - x), 120 + (y < 280 ? y : 560 - y));
    NSRect f;

    if (NSEqualPoints([moved frame].origin, to))
        return;                 /* nothing on the screen changes, so nothing would be told */
    [moved setFrameOrigin:to];
    f = [moved frame];
    middle = CGPointMake(NSMidX(f), CGDisplayBounds(CGMainDisplayID()).size.height - NSMidY(f));
    for (shown = false; !shown; )
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 60, true);
}

static void nothing(void) {}

static void window(void)
{
    moved = open_window(NSMakeRect(80, 140, 400, 300), NSTitledWindowMask, [PatternView class]);
    if (CGRegisterScreenRefreshCallback(changed, NULL) || CGScreenRegisterMoveCallback(scrolled, NULL))
        die(@"the window server tells of no changes of the screen");
    timed("window", move, nothing);
    alarm(60);
    move(CERTAIN);
    CGUnregisterScreenRefreshCallback(changed, NULL);
    CGScreenUnregisterMoveCallback(scrolled, NULL);
    hold("window", moved);
}

/* ---- OpenGL */
static CGLContextObj gl;
static CGLPixelFormatObj format;
static NSOpenGLContext *context;

static NSWindow *gl_window(int width, int height, int depth)
{
    NSOpenGLPixelFormatAttribute want[] = { NSOpenGLPFAWindow, NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24,
        NSOpenGLPFADepthSize, depth, 0 };
    NSOpenGLPixelFormat *f = [[NSOpenGLPixelFormat alloc] initWithAttributes:want];
    NSWindow *w = open_window(NSMakeRect(100, 120, width, height), NSTitledWindowMask, [NSView class]);
    GLint no = 0;

    context = f ? [[NSOpenGLContext alloc] initWithFormat:f shareContext:nil] : nil;
    if (!context)
        die(@"OpenGL gives no context");
    [context setView:[w contentView]];
    [context makeCurrentContext];
    [context setValues:&no forParameter:NSOpenGLCPSwapInterval];
    gl = [context CGLContextObj];
    format = [f CGLPixelFormatObj];
    glViewport(0, 0, width, height);
    return w;
}

static void renderer(const char *name)
{
    printf("renderer %s %s, OpenGL %s\n", name, glGetString(GL_RENDERER), glGetString(GL_VERSION));
}

static void close_gl(const char *name, NSWindow *w)
{
    glFinish();
    if (glGetError())
        die(@"an error of OpenGL");
    hold(name, w);
    [NSOpenGLContext clearCurrentContext];
    [context clearDrawable];
    [context release];
}

static void gl_finish(void) { glFinish(); }

/* ---- image */
static CIContext *ci;
static CIImage *source;
static CIFilter *blur, *hue;

static void image_step(int i)
{
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    [blur setValue:[NSNumber numberWithFloat:4 + i % WARM * 0.25] forKey:@"inputRadius"];
    [hue setValue:[NSNumber numberWithFloat:i * 0.37] forKey:@"inputAngle"];
    [hue setValue:[blur valueForKey:@"outputImage"] forKey:@"inputImage"];
    [ci drawImage:[hue valueForKey:@"outputImage"] inRect:CGRectMake(0, 0, 512, 384) fromRect:CGRectMake(0, 0, 512, 384)];
    [context flushBuffer];
}

static void any_image(const char *name, BOOL cpu)
{
    NSWindow *w = gl_window(512, 384, 0);
    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(NULL, 512, 384, 8, 0, rgb, kCGImageAlphaPremultipliedFirst);
    CGImageRef picture;

    renderer(name);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 512, 0, 384, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    pattern(c, 512, 384);
    picture = CGBitmapContextCreateImage(c);
    source = [[CIImage alloc] initWithCGImage:picture];
    blur = [[CIFilter filterWithName:@"CIGaussianBlur"] retain];
    [blur setValue:source forKey:@"inputImage"];
    hue = [[CIFilter filterWithName:@"CIHueAdjust"] retain];
    ci = [[CIContext contextWithCGLContext:gl pixelFormat:format options:[NSDictionary dictionaryWithObjectsAndKeys:
        (id)rgb, kCIContextOutputColorSpace, (id)rgb, kCIContextWorkingColorSpace,
        [NSNumber numberWithBool:cpu], kCIContextUseSoftwareRenderer, nil]] retain];
    if (!ci || !blur || !hue)
        die(@"no Core Image");
    timed(name, image_step, gl_finish);
    image_step(CERTAIN);
    close_gl(name, w);
}

static void image(void) { any_image("image", NO); }
static void cpu(void) { any_image("cpu", YES); }

/* ---- scene */
enum { AROUND = 32, ACROSS = 24 };
static GLuint torus;

static void corner(int i, int j)
{
    float a = i * 2 * M_PI / AROUND, b = j * 2 * M_PI / ACROSS;
    glNormal3f(cosf(a) * cosf(b), sinf(a) * cosf(b), sinf(b));
    glTexCoord2f(i * 4.0 / AROUND, j * 2.0 / ACROSS);
    glVertex3f(cosf(a) * (1 + 0.4 * cosf(b)), sinf(a) * (1 + 0.4 * cosf(b)), 0.4 * sinf(b));
}

static void scene_step(int i)
{
    int k;

    glClearColor(0.1, 0.1, 0.2, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    for (k = 0; k < 12; k++) {
        glPushMatrix();
        glTranslatef(k % 4 * 2.4 - 3.6, k / 4 * 2.4 - 2.4, -10);
        glRotatef(i * 5 + k * 30, 1, 0.5, 0.25);
        glCallList(torus);
        glPopMatrix();
    }
    [context flushBuffer];
}

static void empty_step(int i)
{
    glClearColor(i % 2, 0.1, 0.2, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    [context flushBuffer];
}

static void any_scene(const char *name, int width, int height, void (*step)(int))
{
    static unsigned char texels[128][128][4];
    const GLfloat place[] = { 5, 5, 5, 1 }, shine[] = { 0.6, 0.6, 0.6, 1 };
    NSWindow *w = gl_window(width, height, 24);
    GLuint texture;
    int i, j;

    renderer(name);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.5, 0.5, -0.375, 0.375, 1, 30);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    for (i = 0; i < 128; i++)
        for (j = 0; j < 128; j++) {
            texels[i][j][0] = (i / 16 + j / 16) % 2 ? 255 : 60;
            texels[i][j][1] = i * 2;
            texels[i][j][2] = j * 2;
            texels[i][j][3] = 255;
        }
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 128, 128, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightfv(GL_LIGHT0, GL_POSITION, place);
    glMaterialfv(GL_FRONT, GL_SPECULAR, shine);
    glMaterialf(GL_FRONT, GL_SHININESS, 20);
    torus = glGenLists(1);
    glNewList(torus, GL_COMPILE);
    for (i = 0; i < AROUND; i++) {
        glBegin(GL_TRIANGLE_STRIP);
        for (j = 0; j <= ACROSS; j++) {
            corner(i, j);
            corner(i + 1, j);
        }
        glEnd();
    }
    glEndList();
    if (glGetError())
        die(@"OpenGL refuses the scene");
    timed(name, step, gl_finish);
    step(CERTAIN);
    close_gl(name, w);
}

static void scene(void) { any_scene("scene", 640, 480, scene_step); }
static void small(void) { any_scene("small", 160, 120, scene_step); }
static void empty(void) { any_scene("empty", 640, 480, empty_step); }

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*make)(void); } all[] = { { "window", window }, { "image", image }, { "scene", scene },
        { "small", small }, { "empty", empty }, { "cpu", cpu } };
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    unsigned i;
    int k;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2 || (seconds = atof(argv[1])) <= 0) {
        fprintf(stderr, "usage: DrawSpeed <seconds> [<drawing> ...]\n");
        return 2;
    }
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    for (i = 0; i < sizeof all / sizeof *all; i++)
        for (k = 2; k <= argc; k++)
            if (k == argc ? argc == 2 && i < 3 : !strcmp(argv[k], all[i].name)) {
                all[i].make();
                break;
            }
    printf("done\n");
    [pool release];
    return 0;
}
