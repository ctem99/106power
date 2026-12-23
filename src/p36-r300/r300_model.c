/*
 * Draws three pictures in OpenGL with Mesa's r300 driver on the Radeon 9700 of QEMU, or with Mesa's software driver.
 *
 * Usage: r300_model [--soft] [--no-draw] <folder> [<picture> ...]
 *   --soft      softpipe draws, and no card is started
 *   --no-draw   r300 works as always, but every packet that draws is made an empty one on its way to the card
 *   <picture>   triangle, texture, program, program2 (program with another fragment program); all when none is named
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

#include "card.h"
#include "r300_winsys.h"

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
   F(Begin) F(BindProgramARB) F(BindTexture) F(Clear) F(ClearColor) F(Color3f) F(DeleteProgramsARB) \
   F(DeleteTextures) F(Disable) F(Enable) F(End) F(GenProgramsARB) F(GenTextures) F(GetError) F(GetIntegerv) \
   F(GetString) F(PixelStorei) F(ProgramStringARB) F(ReadPixels) F(TexCoord2f) F(TexEnvi) F(TexImage2D) \
   F(TexParameteri) F(Vertex2f) F(Viewport)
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

/* ---- a front end of one drawable without a window ---- */

static struct pipe_resource *surfaces[ST_ATTACHMENT_COUNT];
static struct st_visual visual = {
   .buffer_mask = ST_ATTACHMENT_FRONT_LEFT_MASK,
   .color_format = PIPE_FORMAT_B8G8R8A8_UNORM,
   .depth_stencil_format = PIPE_FORMAT_NONE,
   .accum_format = PIPE_FORMAT_NONE,
};

static bool validate(struct st_context *st, struct pipe_frontend_drawable *drawable, const enum st_attachment_type *statts,
                     unsigned count, struct pipe_resource **out, struct pipe_resource **resolve)
{
   struct pipe_screen *screen = drawable->fscreen->screen;

   for (unsigned i = 0; i < count; i++) {
      const struct pipe_resource wanted = {
         .target = PIPE_TEXTURE_2D, .format = visual.color_format, .width0 = SIZE, .height0 = SIZE, .depth0 = 1,
         .array_size = 1, .usage = PIPE_USAGE_DEFAULT, .bind = PIPE_BIND_RENDER_TARGET,
      };
      if (statts[i] != ST_ATTACHMENT_FRONT_LEFT)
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
   driParseConfigFiles(&options, &info, 0, "r300", NULL, NULL, NULL, 0, NULL, 0);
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

static const struct {
   const char *name;
   void (*draw)(void);
} pictures[] = {
   { "triangle", draw_triangle },
   { "texture", draw_texture },
   { "program", draw_program1 },
   { "program2", draw_program2 },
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

int main(int argc, char **argv)
{
   struct pipe_frontend_screen fscreen = { .get_param = get_param };
   struct pipe_frontend_drawable drawable = {
      .stamp = 1, .ID = 1, .fscreen = &fscreen, .visual = &visual, .flush_front = flush_front, .validate = validate,
      .flush_swapbuffers = flush_swapbuffers,
   };
   struct st_context_attribs attribs = { .profile = API_OPENGL_COMPAT, .major = 1, .minor = 0, .visual = visual };
   struct radeon_winsys *ws = NULL;
   enum st_context_error error;
   struct st_context *st;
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
   st = st_api_create_context(&fscreen, &attribs, &error, NULL);
   if (!st)
      fail("no OpenGL context: %d", error);
   if (!st_api_make_current(st, &drawable, &drawable))
      fail("the context does not take the drawable");
   find_functions();
   printf("%s, OpenGL %s\n", (const char *)gl.GetString(GL_RENDERER), (const char *)gl.GetString(GL_VERSION));

   for (unsigned i = 0; i < ARRAY_SIZE(pictures); i++) {
      bool wanted = at == argc;
      for (int k = at; k < argc; k++)
         wanted |= !strcmp(argv[k], pictures[i].name);
      if (!wanted)
         continue;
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
