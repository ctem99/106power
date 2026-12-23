/*
 * Draws pictures in OpenGL with Mesa's r300 driver on a Radeon 9700, or with Mesa's software driver.  The card is that of
 * QEMU, reached without a guest (card.c); built with R300_ACCEL the program runs in Mac OS X and reaches the card through
 * RadeonAccel.kext (src/p36-gl).
 *
 * Usage: r300_model [--soft] [--no-draw] <folder> [<picture> ...]
 *   --soft      softpipe draws, and no card is started
 *   --no-draw   r300 works as always, but every packet that draws is made an empty one on its way to the card
 *   <picture>   a name of the list "pictures" below; all when none is named
 * Writes <folder>/<picture>.ppm, 256 by 256.  $R300_QEMU: the QEMU's install folder (card.c).
 * Exits 0 when every picture was drawn and written, whatever it shows; 2 when not.
 *
 * SPDX-License-Identifier: MIT
 */
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef R300_ACCEL
#include "accel_winsys.h"
#define card_open(folder) ((void)0)
#define card_close() ((void)0)
#define r300_model_winsys_create accel_winsys_create
#define r300_model_winsys_report accel_winsys_report
#else
#include "card.h"
#include "r300_winsys.h"
#endif

#include "frontend/api.h"
#include "glapi/glapi/glapi.h"
#include "pipe/p_screen.h"
#include "r300/r300_public.h"
#include "softpipe/sp_public.h"
#include "state_tracker/st_context.h"
#include "sw/null/null_sw_winsys.h"
#include "util/driconf.h"
#include "util/u_inlines.h"
#include "util/xmlconfig.h"

#define SIZE 256

static _Noreturn void fail(const char *format, ...)
{
   va_list args;

   fputs("r300_model: ", stderr);
   va_start(args, format);
   vfprintf(stderr, format, args);
   va_end(args);
   fputc('\n', stderr);
   exit(2);
}

/* OpenGL's functions, found by their names as a program finds them through its window system. */
#define FUNCTIONS(F) \
   F(Begin) F(BindBuffer) F(BindProgramARB) F(BindTexture) F(BufferData) F(Clear) F(ClearColor) F(ClearDepth) \
   F(ClearStencil) F(Color3f) F(ColorPointer) F(DeleteBuffers) F(DeleteProgramsARB) F(DeleteTextures) F(DepthFunc) \
   F(Disable) F(DisableClientState) F(DrawElements) F(Enable) F(EnableClientState) F(End) F(GenBuffers) \
   F(GenProgramsARB) F(GenTextures) F(GetError) F(GetIntegerv) F(GetString) F(PixelStorei) F(ProgramStringARB) \
   F(ReadPixels) F(StencilFunc) F(StencilOp) F(TexCoord2f) F(TexCoordPointer) F(TexEnvi) F(TexImage2D) \
   F(TexParameteri) F(Vertex2f) F(Vertex3f) F(VertexPointer) F(Viewport)
#define MEMBER(name) __typeof__(gl##name) *name;
static struct { FUNCTIONS(MEMBER) } gl;

static void find_functions(void)
{
#define FIND(name) \
   gl.name = (__typeof__(gl.name))_mesa_glapi_get_proc_address("gl" #name); \
   if (!gl.name) \
      fail("no gl" #name);
   FUNCTIONS(FIND)
}

/* ---- a front end without a window: a drawable and a context for each picture ---- */

static struct pipe_resource *surfaces[ST_ATTACHMENT_COUNT];
static struct st_visual visual;

static bool validate(struct st_context *st, struct pipe_frontend_drawable *drawable, const enum st_attachment_type *statts,
                     unsigned count, struct pipe_resource **out, struct pipe_resource **resolve)
{
   struct pipe_screen *screen = drawable->fscreen->screen;

   for (unsigned i = 0; i < count; i++) {
      const bool depth = statts[i] == ST_ATTACHMENT_DEPTH_STENCIL;
      const struct pipe_resource wanted = {
         .target = PIPE_TEXTURE_2D, .format = depth ? visual.depth_stencil_format : visual.color_format, .width0 = SIZE,
         .height0 = SIZE, .depth0 = 1, .array_size = 1, .usage = PIPE_USAGE_DEFAULT,
         .bind = depth ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET,
      };
      if (!depth && statts[i] != ST_ATTACHMENT_FRONT_LEFT)
         return false;
      if (!surfaces[statts[i]])
         surfaces[statts[i]] = screen->resource_create(screen, &wanted);
      if (!surfaces[statts[i]])
         return false;
      pipe_resource_reference(&out[i], surfaces[statts[i]]);
   }
   return true;
}

static bool flush_front(struct st_context *st, struct pipe_frontend_drawable *drawable, enum st_attachment_type statt)
{
   return true;
}

static bool flush_swapbuffers(struct st_context *st, struct pipe_frontend_drawable *drawable)
{
   return true;
}

static int get_param(struct pipe_frontend_screen *fscreen, enum st_manager_param param)
{
   return 0;
}

static struct pipe_screen *r300_screen(struct radeon_winsys *ws)
{
   static const driOptionDescription known[] = {
#include "pipe-loader/driinfo_gallium.h"
#include "r300/driinfo_r300.h"
   };
   static driOptionCache info, options;
   static struct pipe_screen_config config = { .options = &options, .options_info = &info };

   driParseOptionInfo(&info, known, ARRAY_SIZE(known));
#ifdef R300_ACCEL /* built with a later Mesa */
   driParseConfigFiles(&options, &info, &(driConfigFileParseParams){ .driverName = "r300" });
#else
   driParseConfigFiles(&options, &info, 0, "r300", NULL, NULL, NULL, 0, NULL, 0);
#endif
   return r300_screen_create(ws, &config);
}

/* ---- the pictures ---- */

static void check_gl(const char *what)
{
   const GLenum error = gl.GetError();

   if (error != GL_NO_ERROR)
      fail("%s: OpenGL error %#x", what, error);
}

static void clear(float r, float g, float b)
{
   gl.Viewport(0, 0, SIZE, SIZE);
   gl.ClearColor(r, g, b, 1);
   gl.Clear(GL_COLOR_BUFFER_BIT);
}

static void three_corners(void)
{
   gl.Begin(GL_TRIANGLES);
   gl.Color3f(1, 0, 0); gl.TexCoord2f(0, 0); gl.Vertex2f(-0.9f, -0.8f);
   gl.Color3f(0, 1, 0); gl.TexCoord2f(1, 0); gl.Vertex2f(0.8f, -0.6f);
   gl.Color3f(0, 0, 1); gl.TexCoord2f(0.4f, 1); gl.Vertex2f(-0.1f, 0.9f);
   gl.End();
}

static void draw_triangle(void)
{
   clear(0.1f, 0.2f, 0.3f);
   three_corners();
}

/* A texture without symmetry, so that one that is mirrored, turned or has its colours exchanged is another picture. */
static void draw_texture(void)
{
   static GLubyte texels[32][64][4];
   GLuint name;

   for (int y = 0; y < 32; y++) {
      for (int x = 0; x < 64; x++) {
         texels[y][x][0] = 4 * x;
         texels[y][x][1] = 8 * y;
         texels[y][x][2] = (x / 8 + y / 8) % 2 ? 255 : 0;
         texels[y][x][3] = 255;
      }
   }
   clear(0.3f, 0.2f, 0.1f);
   gl.GenTextures(1, &name);
   gl.BindTexture(GL_TEXTURE_2D, name);
   gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
   gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
   gl.Enable(GL_TEXTURE_2D);
   three_corners();
   gl.Disable(GL_TEXTURE_2D);
   gl.DeleteTextures(1, &name);
}

/* Rings around a point: the distance (DP3, RSQ), a power of it (EX2) and its fraction mix the colour with another one. */
static void draw_program(const char *rings, const char *mix)
{
   char text[1024];
   GLuint name;
   GLint at;

   snprintf(text, sizeof(text),
            "!!ARBfp1.0\n"
            "PARAM centre = { 0.45, 0.4, 0, 0 };\n"
            "PARAM number = { %s, -3.0, 0.5, 1.0 };\n"
            "TEMP way, ring, mixed;\n"
            "SUB way, fragment.texcoord[0], centre;\n"
            "MUL way, way, { 1, 1, 0, 0 };\n"
            "DP3 ring.x, way, way;\n"
            "ADD ring.x, ring.x, 0.0001;\n"
            "RSQ ring.y, ring.x;\n"
            "MUL ring.x, ring.x, ring.y;\n"
            "MUL ring.z, ring.x, number.y;\n"
            "EX2 ring.z, ring.z;\n"
            "FRC ring.w, ring.y;\n"
            "MAD_SAT ring.w, ring.x, number.x, -number.z;\n"
            "%s\n"
            "MUL mixed, mixed, ring.z;\n"
            "MOV mixed.w, number.w;\n"
            "MOV result.color, mixed;\n"
            "END\n", rings, mix);
   clear(0, 0.25f, 0.25f);
   gl.GenProgramsARB(1, &name);
   gl.BindProgramARB(GL_FRAGMENT_PROGRAM_ARB, name);
   gl.ProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, strlen(text), text);
   gl.GetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &at);
   if (at != -1)
      fail("the fragment program at %d: %s", at, (const char *)gl.GetString(GL_PROGRAM_ERROR_STRING_ARB));
   gl.Enable(GL_FRAGMENT_PROGRAM_ARB);
   three_corners();
   gl.Disable(GL_FRAGMENT_PROGRAM_ARB);
   gl.DeleteProgramsARB(1, &name);
}

static void draw_program1(void)
{
   draw_program("4.0", "LRP mixed, ring.w, fragment.color, { 1, 1, 0, 1 };");
}

static void draw_program2(void)
{
   draw_program("4.0", "LRP mixed, ring.w, fragment.color.gbra, { 0, 1, 1, 1 };");
}

static void leaning_triangle(float z0, float z1, float z2, float turn)
{
   gl.Begin(GL_TRIANGLES);
   gl.Color3f(turn, 0.2f, 1 - turn); gl.Vertex3f(-0.9f, -0.7f * turn, z0);
   gl.Color3f(1, turn, 0); gl.Vertex3f(0.9f, -0.8f, z1);
   gl.Color3f(0, 1, turn); gl.Vertex3f(0.3f - turn, 0.9f, z2);
   gl.End();
}

/* Two triangles that go through each other, each hidden where the other is nearer; then one that shows only where it is
 * behind what is there, so that the ground's cleared depth counts too. */
static void draw_depth(void)
{
   clear(0.2f, 0.1f, 0.3f);
   gl.ClearDepth(0.75);
   gl.Clear(GL_DEPTH_BUFFER_BIT);
   gl.Enable(GL_DEPTH_TEST);
   gl.DepthFunc(GL_LESS);
   leaning_triangle(-0.8f, 0.9f, 0.1f, 1);
   leaning_triangle(0.45f, -0.7f, 0.2f, 0);
   gl.DepthFunc(GL_GREATER);
   leaning_triangle(0.9f, 0.3f, 0.6f, 0.5f);
   gl.Disable(GL_DEPTH_TEST);
}

/* A triangle marks the stencil where it passes the depth test; another is drawn where the mark is not. */
static void draw_stencil(void)
{
   draw_depth();
   gl.ClearStencil(5);
   gl.Clear(GL_STENCIL_BUFFER_BIT);
   gl.Enable(GL_DEPTH_TEST);
   gl.Enable(GL_STENCIL_TEST);
   gl.DepthFunc(GL_LESS);
   gl.StencilFunc(GL_ALWAYS, 0x5a, 0xff);
   gl.StencilOp(GL_KEEP, GL_INCR, GL_REPLACE);
   leaning_triangle(-0.2f, 0.2f, -0.9f, 0.3f);
   gl.Disable(GL_DEPTH_TEST);
   gl.StencilFunc(GL_NOTEQUAL, 0x5a, 0xff);
   gl.StencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
   leaning_triangle(0, 0, 0, 0.8f);
   gl.Disable(GL_STENCIL_TEST);
}

/* Four squares from buffers: places as floats, colours as bytes, indices of 16 bits; each with a texture whose texels are of
 * 16 bits or 8, and made small enough that a smaller level of it shows. */
static void draw_buffers(void)
{
   static const struct { GLenum internal, format, type; } kinds[4] = {
      { GL_RGB5, GL_RGB, GL_UNSIGNED_SHORT_5_6_5 }, { GL_RGB5_A1, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV },
      { GL_RGBA4, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV }, { GL_LUMINANCE8, GL_LUMINANCE, GL_UNSIGNED_BYTE },
   };
   struct { GLfloat x, y, s, t; GLubyte colour[4]; } corners[16];
   GLushort indices[24];
   GLuint buffers[2], textures[4];

   for (int i = 0; i < 16; i++) {
      const int square = i / 4, right = (i & 1) ^ (i >> 1 & 1), up = i >> 1 & 1;
      corners[i].x = -0.9f + 0.95f * (square & 1) + 0.8f * right;
      corners[i].y = -0.9f + 0.95f * (square >> 1) + 0.8f * up;
      corners[i].s = right * (square == 3 ? 4 : 1);
      corners[i].t = up * (square == 3 ? 4 : 1);
      corners[i].colour[0] = 255 - 60 * right;
      corners[i].colour[1] = 160 + 90 * up;
      corners[i].colour[2] = 255 - 40 * square;
      corners[i].colour[3] = 255;
   }
   for (int i = 0; i < 24; i++)
      indices[i] = i / 6 * 4 + (GLushort[]){ 0, 1, 2, 0, 2, 3 }[i % 6];
   clear(0.1f, 0.3f, 0.1f);
   gl.GenBuffers(2, buffers);
   gl.BindBuffer(GL_ARRAY_BUFFER, buffers[0]);
   gl.BufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
   gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
   gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
   gl.VertexPointer(2, GL_FLOAT, sizeof(corners[0]), (void *)0);
   gl.TexCoordPointer(2, GL_FLOAT, sizeof(corners[0]), (void *)8);
   gl.ColorPointer(4, GL_UNSIGNED_BYTE, sizeof(corners[0]), (void *)16);
   gl.EnableClientState(GL_VERTEX_ARRAY);
   gl.EnableClientState(GL_TEXTURE_COORD_ARRAY);
   gl.EnableClientState(GL_COLOR_ARRAY);
   gl.GenTextures(4, textures);
   gl.Enable(GL_TEXTURE_2D);
   gl.TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
   gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
   for (int k = 0; k < 4; k++) {
      gl.BindTexture(GL_TEXTURE_2D, textures[k]);
      gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
      gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      for (int level = 0, size = 64; size; level++, size /= 2) {
         static GLushort texels[64 * 64];
         for (int i = 0; i < size * size; i++) {
            const int x = i % size * 32 / size, y = i / size * 32 / size;
            switch (k) {
            case 0: texels[i] = x << 11 | (y << 1 | y >> 4) << 5 | (level * 7 & 31); break;
            case 1: texels[i] = 0x8000 | y << 10 | (level * 9 & 31) << 5 | x; break;
            case 2: texels[i] = 0xf000 | (x / 2) << 8 | (level * 3 & 15) << 4 | y / 2; break;
            case 3: ((GLubyte *)texels)[i] = 40 + 4 * x + 2 * y + 6 * level; break;
            }
         }
         gl.TexImage2D(GL_TEXTURE_2D, level, kinds[k].internal, size, size, 0, kinds[k].format, kinds[k].type, texels);
      }
      gl.DrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (void *)(size_t)(12 * k));
   }
   gl.Disable(GL_TEXTURE_2D);
   gl.DisableClientState(GL_VERTEX_ARRAY);
   gl.DisableClientState(GL_TEXTURE_COORD_ARRAY);
   gl.DisableClientState(GL_COLOR_ARRAY);
   gl.BindBuffer(GL_ARRAY_BUFFER, 0);
   gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
   gl.DeleteBuffers(2, buffers);
   gl.DeleteTextures(4, textures);
}

static const struct {
   const char *name;
   void (*draw)(void);
   enum pipe_format colour, depth;
} pictures[] = {
   { "triangle", draw_triangle, PIPE_FORMAT_B8G8R8A8_UNORM },
   { "texture", draw_texture, PIPE_FORMAT_B8G8R8A8_UNORM },
   { "program", draw_program1, PIPE_FORMAT_B8G8R8A8_UNORM },
   { "program2", draw_program2, PIPE_FORMAT_B8G8R8A8_UNORM },
   { "buffers", draw_buffers, PIPE_FORMAT_B8G8R8A8_UNORM },
   { "depth", draw_depth, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_S8_UINT_Z24_UNORM },
   { "stencil", draw_stencil, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_S8_UINT_Z24_UNORM },
   { "depth16", draw_depth, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_Z16_UNORM },
   { "texture1555", draw_texture, PIPE_FORMAT_B5G5R5A1_UNORM },
   { "depth1555", draw_depth, PIPE_FORMAT_B5G5R5A1_UNORM, PIPE_FORMAT_Z16_UNORM },
   { "texture565", draw_texture, PIPE_FORMAT_B5G6R5_UNORM },
};

static void write_picture(const char *folder, const char *name)
{
   static GLubyte pixels[SIZE][SIZE][4];
   char path[1024];
   FILE *f;

   gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
   gl.ReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
   check_gl(name);
   snprintf(path, sizeof(path), "%s/%s.ppm", folder, name);
   f = fopen(path, "wb");
   if (!f)
      fail("cannot write %s", path);
   fprintf(f, "P6\n%d %d\n255\n", SIZE, SIZE);
   for (int y = SIZE - 1; y >= 0; y--) {
      for (int x = 0; x < SIZE; x++)
         fwrite(pixels[y][x], 1, 3, f);
   }
   if (ferror(f) | fclose(f))
      fail("cannot write %s", path);
}

/* A new context with a new drawable of the picture's formats; those before stay as they are until the program ends. */
static void start_context(struct pipe_frontend_screen *fscreen, struct pipe_frontend_drawable *drawable, unsigned which)
{
   const bool depth = pictures[which].depth != PIPE_FORMAT_NONE;
   enum st_context_error error;
   struct st_context *st;

   visual = (struct st_visual){
      .buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK | (depth ? ST_ATTACHMENT_DEPTH_STENCIL_MASK : 0),
      .color_format = pictures[which].colour, .depth_stencil_format = pictures[which].depth,
   };
   memset(surfaces, 0, sizeof(surfaces));
   *drawable = (struct pipe_frontend_drawable){
      .stamp = 1, .ID = which + 1, .fscreen = fscreen, .visual = &visual, .flush_front = flush_front, .validate = validate,
      .flush_swapbuffers = flush_swapbuffers,
   };
   st = st_api_create_context(fscreen, &(struct st_context_attribs){ .profile = API_OPENGL_COMPAT, .major = 1,
                              .visual = visual }, &error, NULL);
   if (!st)
      fail("%s: no OpenGL context: %d", pictures[which].name, error);
   if (!st_api_make_current(st, drawable, drawable))
      fail("%s: the context does not take the drawable", pictures[which].name);
   find_functions();
   gl.Disable(GL_DITHER);
}

int main(int argc, char **argv)
{
   struct pipe_frontend_screen fscreen = { .get_param = get_param };
   static struct pipe_frontend_drawable drawables[ARRAY_SIZE(pictures)];
   struct radeon_winsys *ws = NULL;
   bool soft = false, no_draw = false;
   const char *folder;
   int at = 1, drawn = 0;

   for (; at < argc && !strncmp(argv[at], "--", 2); at++) {
      if (!strcmp(argv[at], "--soft"))
         soft = true;
      else if (!strcmp(argv[at], "--no-draw"))
         no_draw = true;
      else
         fail("no option %s", argv[at]);
   }
   if (at == argc || (soft && no_draw))
      fail("usage: r300_model [--soft] [--no-draw] <folder> [<picture> ...]");
   folder = argv[at++];
   setvbuf(stdout, NULL, _IOLBF, 0);

   if (soft) {
      fscreen.screen = softpipe_create_screen(null_sw_create());
   } else {
      card_open(folder);
      ws = r300_model_winsys_create(no_draw);
      fscreen.screen = r300_screen(ws);
   }
   if (!fscreen.screen)
      fail("no driver");
   for (unsigned i = 0; i < ARRAY_SIZE(pictures); i++) {
      bool wanted = at == argc;
      for (int k = at; k < argc; k++)
         wanted |= !strcmp(argv[k], pictures[i].name);
      if (!wanted)
         continue;
      start_context(&fscreen, &drawables[i], i);
      if (!drawn)
         printf("%s, OpenGL %s\n", (const char *)gl.GetString(GL_RENDERER), (const char *)gl.GetString(GL_VERSION));
      pictures[i].draw();
      check_gl(pictures[i].name);
      write_picture(folder, pictures[i].name);
      printf("drawn %s\n", pictures[i].name);
      drawn++;
   }
   if (!drawn || (at < argc && drawn != argc - at))
      fail("%d of %d pictures known", drawn, argc - at);
   if (ws) {
      r300_model_winsys_report(ws);
      card_close();
   }
   /* The process ends here; the context is not taken down piece by piece. */
   return 0;
}
