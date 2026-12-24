/*
 * An ordinary OpenGL program with a window: an NSOpenGLView with a double buffer and a depth buffer.
 *   GLWindow card|soft|empty <out.ppm> [<x> <y>] [hold]
 * card asks for an accelerated renderer, soft for Apple's software renderer by its id, empty is card with the draws left out, the
 * window's colour alone.  The picture is a lit cube with a texture and perspective, a triangle through it that the depth test
 * cuts, a blended one over both, and a strip of a vertex buffer.
 * Prints the bits of its own pointers, the renderer's strings, "accelerated <n>" and "error <OpenGL's>", then writes what the
 * display's own memory shows of the window's inside, not what OpenGL reads back.  With hold, "hold" is printed then, and it goes on at a line of its input.
 * Exits 0 when the picture is written.
 */
#import <Cocoa/Cocoa.h>
#include <OpenGL/CGLRenderers.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glu.h>
#include <stdio.h>
#include <string.h>

enum { SIDE = 256 };

static void draw(int empty)
{
	static const GLfloat faces[6][4][3] = {
		{{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}}, {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},
		{{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}}, {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},
		{{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}}, {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}}};
	static const GLfloat normals[6][3] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
	static const GLfloat corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
	static const GLfloat light[4] = {0.4f, 0.6f, 1.0f, 0.0f};
	static const GLfloat strip[8][5] = {
		{-0.9f, -0.95f, 1, 0, 0}, {-0.9f, -0.75f, 1, 0, 0}, {-0.3f, -0.95f, 0, 1, 0}, {-0.3f, -0.75f, 0, 1, 0},
		{0.3f, -0.95f, 0, 0, 1}, {0.3f, -0.75f, 0, 0, 1}, {0.9f, -0.95f, 1, 1, 0}, {0.9f, -0.75f, 1, 1, 0}};
	GLubyte texels[8][8][4];
	GLuint texture, buffer;
	int i, j;

	for (i = 0; i < 8; i++)
		for (j = 0; j < 8; j++) {
			texels[i][j][0] = (i ^ j) & 1 ? 0xf0 : 0x40;
			texels[i][j][1] = i * 32;
			texels[i][j][2] = j * 32;
			texels[i][j][3] = 0xff;
		}
	glViewport(0, 0, SIDE, SIDE);
	glClearColor(0.125f, 0.25f, 0.5f, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	if (empty)
		return;
	glEnable(GL_DEPTH_TEST);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	gluPerspective(45, 1, 1, 20);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glLightfv(GL_LIGHT0, GL_POSITION, light);
	glTranslatef(0, 0.2f, -5);
	glRotatef(30, 1, 0, 0);
	glRotatef(40, 0, 1, 0);

	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_LIGHTING);
	glEnable(GL_LIGHT0);
	glBegin(GL_QUADS);
	for (i = 0; i < 6; i++) {
		glNormal3fv(normals[i]);
		for (j = 0; j < 4; j++) {
			glTexCoord2fv(corners[j]);
			glVertex3fv(faces[i][j]);
		}
	}
	glEnd();
	glDisable(GL_LIGHTING);
	glDisable(GL_TEXTURE_2D);

	glBegin(GL_TRIANGLES);
	glColor3f(1, 0.5f, 0);
	glVertex3f(-1.8f, 0, 0.2f);
	glVertex3f(1.8f, 0.3f, 0.2f);
	glVertex3f(0, 1.6f, 0.2f);
	glEnd();

	glDisable(GL_DEPTH_TEST);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(0, 1, 0, 0.5f);
	glBegin(GL_TRIANGLES);
	glVertex2f(-0.9f, 0.9f);
	glVertex2f(-0.9f, -0.5f);
	glVertex2f(0.3f, 0.9f);
	glEnd();
	glDisable(GL_BLEND);

	glGenBuffers(1, &buffer);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(strip), strip, GL_STATIC_DRAW);
	glVertexPointer(2, GL_FLOAT, sizeof(strip[0]), (void *)0);
	glColorPointer(3, GL_FLOAT, sizeof(strip[0]), (void *)(2 * sizeof(GLfloat)));
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 8);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDeleteBuffers(1, &buffer);
	glDeleteTextures(1, &texture);
}

static int save(const char *name, int left, int top)
{
	const uint8_t *base = CGDisplayBaseAddress(kCGDirectMainDisplay);
	size_t pitch = CGDisplayBytesPerRow(kCGDirectMainDisplay);
	FILE *f;
	int x, y;

	if (!base || CGDisplayBitsPerPixel(kCGDirectMainDisplay) != 32 || !(f = fopen(name, "wb")))
		return 0;
	fprintf(f, "P6\n%d %d\n255\n", SIDE, SIDE);
	for (y = 0; y < SIDE; y++)
		for (x = 0; x < SIDE; x++) {
			uint32_t p = *(const volatile uint32_t *)(base + (top + y) * pitch + (left + x) * 4);

			putc(p >> 16 & 0xff, f);
			putc(p >> 8 & 0xff, f);
			putc(p & 0xff, f);
		}
	return fclose(f) == 0;
}

int main(int argc, char **argv)
{
	NSOpenGLPixelFormatAttribute card[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated, NSOpenGLPFANoRecovery, NSOpenGLPFAColorSize, 24,
		NSOpenGLPFADepthSize, 24, 0};
	NSOpenGLPixelFormatAttribute soft[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFARendererID, kCGLRendererGenericFloatID, NSOpenGLPFAColorSize, 24,
		NSOpenGLPFADepthSize, 24, 0};
	NSOpenGLPixelFormat *format;
	NSOpenGLView *view;
	NSWindow *window;
	NSRect screen, frame;
	int left, top, i, saved;
	GLint accelerated = -1;
	char line[8];

	if (argc < 3)
		return 2;
	left = argc > 4 ? atoi(argv[3]) : 200;
	top = argc > 4 ? atoi(argv[4]) : 200;
	[[NSAutoreleasePool alloc] init];
	[NSApplication sharedApplication];
	screen = [[NSScreen mainScreen] frame];
	frame = NSMakeRect(left, screen.size.height - top - SIDE, SIDE, SIDE);
	window = [[NSWindow alloc] initWithContentRect:frame styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
	[window setTitle:@"GLWindow"];
	[window setLevel:NSFloatingWindowLevel];
	format = [[NSOpenGLPixelFormat alloc] initWithAttributes:strcmp(argv[1], "soft") ? card : soft];
	if (!format) {
		puts("no pixel format");
		return 1;
	}
	view = [[NSOpenGLView alloc] initWithFrame:NSMakeRect(0, 0, SIDE, SIDE) pixelFormat:format];
	[window setContentView:view];
	[window orderFrontRegardless];
	[[view openGLContext] makeCurrentContext];
	[format getValues:&accelerated forAttribute:NSOpenGLPFAAccelerated forVirtualScreen:[[view openGLContext] currentVirtualScreen]];
	printf("bits %d\nvendor %s\nrenderer %s\nversion %s\naccelerated %d\n", (int)sizeof(void *) * 8,
		glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION), (int)accelerated);
	/* The window server tells the surface's shape while events are waited for. */
	for (i = 0; i < 20; i++) {
		NSEvent *event;

		draw(!strcmp(argv[1], "empty"));
		if (i == 19)
			printf("error 0x%x\n", glGetError());
		[[view openGLContext] flushBuffer];
		while ((event = [NSApp nextEventMatchingMask:NSAnyEventMask untilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]
			inMode:NSDefaultRunLoopMode dequeue:YES]) != nil)
			[NSApp sendEvent:event];
	}
	glFinish();
	saved = save(argv[2], left, top);
	puts(saved ? "saved" : "the display's memory cannot be read");
	if (argc > 5 || (argc == 4 && !strcmp(argv[3], "hold"))) {
		puts("hold");
		fflush(stdout);
		if (!fgets(line, sizeof(line), stdin))
			return 1;
	}
	return !saved;
}
