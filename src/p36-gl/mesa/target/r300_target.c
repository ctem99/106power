/*
 * The card under Firebrand's OpenGL driver bundle: Mesa's r300 driver over RadeonAccel.kext, in the place of Firebrand's
 * rdn_target.c with its own kext.  The interface is that file's (rdn_target.h).
 *
 * A picture outside Mesa is named by a number, its place in video memory.  Here these are
 *   - the stores of windows' surfaces.  The kext makes them when the window server tells it a surface's shape, and lends them;
 *     this file keeps the loan of each one it was asked for until the surface has another store or none;
 *   - what the bundle allocates for itself, for pbuffers;
 *   - the screen.
 *
 * SPDX-License-Identifier: MIT
 */
#include <IOKit/IOKitLib.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "AccelUser.h"
#include "accel_winsys.h"
#include "pipe/p_screen.h"
#include "r300/r300_public.h"
#include "rdn_target.h"
#include "util/driconf.h"
#include "util/macros.h"
#include "util/u_math.h"
#include "util/u_inlines.h"
#include "util/xmlconfig.h"
#include "winsys/radeon_winsys.h"

struct pipe_screen *osmesa_create_screen(void);

/* The driver measures a picture in whole tiles, linear ones too; it draws no line below the height.  The kext's stores have them. */
#define STORE_LINES 16

struct store {
   uint32_t offset;
   uint32_t surface;                           /* whose it is, or 0: the bundle's own */
   struct pb_buffer_lean *buffer;
   struct store *next;
};

static struct radeon_winsys *winsys;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* of what follows */
static struct store *stores;
static struct { struct AccelUserSurface shape; struct pb_buffer_lean *buffer; volatile uint32_t *pixels; } screen;

void (*rdn_target_vram_free_hook)(uint32_t offset);

static uint32_t offset_of(uint64_t address)
{
   return (uint32_t)(address - accel_winsys_video_base(winsys));
}

static void give_back(uint32_t handle)
{
   const uint64_t in[1] = { handle };

   IOConnectCallMethod(accel_winsys_connection(winsys), kAccelFree, in, 1, NULL, 0, NULL, NULL, NULL, NULL);
}

static kern_return_t lent(uint32_t selector, const uint64_t *in, uint32_t count, struct AccelUserSurface *shape)
{
   size_t size = sizeof(*shape);

   memset(shape, 0, size);
   return IOConnectCallMethod(accel_winsys_connection(winsys), selector, in, count, NULL, 0, NULL, NULL, shape, &size);
}

/* Mesa forgets what it made of the store, then the store goes; its last user on the card still has it. */
static void drop(struct store *store)
{
   if (rdn_target_vram_free_hook)
      rdn_target_vram_free_hook(store->offset);
   radeon_bo_reference(winsys, &store->buffer, NULL);
   free(store);
}

/* the stores of a surface other than the one at `keep`; the list is locked, what is taken from it is the caller's to drop */
static struct store *take(uint32_t surface, uint32_t keep)
{
   struct store **link = &stores, *store, *taken = NULL;

   while ((store = *link) != NULL) {
      if (store->surface == surface && store->offset != keep) {
         *link = store->next;
         store->next = taken;
         taken = store;
      } else
         link = &store->next;
   }
   return taken;
}

static void drop_all(struct store *store)
{
   struct store *next;

   for (; store; store = next) {
      next = store->next;
      drop(store);
   }
}

static bool refresh_screen(void)                /* the list is locked */
{
   struct AccelUserSurface now;
   uint64_t in[1], out[2];
   uint32_t count = 2;

   if (!winsys || lent(kAccelScreenBuffer, NULL, 0, &now) != KERN_SUCCESS)
      return false;
   if (screen.buffer && now.address == screen.shape.address && now.width == screen.shape.width &&
       now.height == screen.shape.height && now.pitch == screen.shape.pitch && now.bytes == screen.shape.bytes) {
      give_back(now.handle);
      return true;
   }
   if (screen.buffer)
      radeon_bo_reference(winsys, &screen.buffer, NULL);
   screen.shape = now;
   screen.pixels = NULL;
   screen.buffer = accel_buffer_lent(winsys, now.handle, now.address, (uint64_t)now.pitch * align(now.height, STORE_LINES));
   if (!screen.buffer) {
      give_back(now.handle);
      return false;
   }
   in[0] = now.handle;
   if (IOConnectCallMethod(accel_winsys_connection(winsys), kAccelMap, in, 1, NULL, 0, out, &count, NULL, NULL) == KERN_SUCCESS)
      screen.pixels = (volatile uint32_t *)(uintptr_t)out[0];
   return true;
}

/* what Mesa asks when it imports a picture */
static struct pb_buffer_lean *find(unsigned handle, unsigned offset)
{
   struct pb_buffer_lean *found = NULL;
   struct store *store;

   pthread_mutex_lock(&lock);
   if (handle == RDN_TARGET_SCREEN_HANDLE) {
      if (screen.buffer || refresh_screen())
         radeon_bo_reference(winsys, &found, screen.buffer);
   } else if (handle == RDN_TARGET_VRAM_HANDLE) {
      for (store = stores; store && store->offset != offset; store = store->next) {}
      if (store)
         radeon_bo_reference(winsys, &found, store->buffer);
   }
   pthread_mutex_unlock(&lock);
   return found;
}

bool rdn_target_screen(volatile uint32_t **pixels, uint32_t *width, uint32_t *height, uint32_t *pitch)
{
   bool there;

   pthread_mutex_lock(&lock);
   there = refresh_screen() && screen.shape.bytes == 4 && screen.pixels;
   if (there) {
      *pixels = screen.pixels;
      *width = screen.shape.width;
      *height = screen.shape.height;
      *pitch = screen.shape.pitch / 4;
   }
   pthread_mutex_unlock(&lock);
   return there;
}

/* ---- surfaces ---- */

bool rdn_target_surface_kernel(void)
{
   return true;
}

/* Core Image knows a card by this name's beginning, "ATI Radeon " (QuartzCore's strings). */
const char *rdn_target_renderer(void)
{
   return "ATI Radeon R300 (Mesa r300)";
}

/* info: the surface, its store's offset, bytes a line, width, height; all but the first 0 while it has no store */
bool rdn_target_surface_query(uint32_t id, uint32_t info[5], bool *found)
{
   const uint64_t in[1] = { id };
   struct AccelUserSurface shape;
   struct store *store, *gone;
   kern_return_t result;
   uint32_t offset;

   memset(info, 0, 5 * sizeof(info[0]));
   *found = false;
   if (!winsys)
      return false;
   pthread_mutex_lock(&lock);
   result = lent(kAccelSurfaceBuffer, in, 1, &shape);
   if (result != KERN_SUCCESS) {
      gone = take(id, 0);
      pthread_mutex_unlock(&lock);
      drop_all(gone);
      *found = result == kIOReturnNotReady;    /* the window server has not told its shape yet */
      info[0] = id;
      return *found || result == kIOReturnNotFound;
   }
   offset = offset_of(shape.address);
   /* the loan that is kept makes sure that another store has another place */
   for (store = stores; store && store->offset != offset; store = store->next) {}
   if (store)
      give_back(shape.handle);
   else {
      store = calloc(1, sizeof(*store));
      if (store)
         store->buffer = accel_buffer_lent(winsys, shape.handle, shape.address, (uint64_t)shape.pitch * align(shape.height, STORE_LINES));
      if (!store || !store->buffer) {
         give_back(shape.handle);
         free(store);
         pthread_mutex_unlock(&lock);
         return false;
      }
      store->offset = offset;
      store->surface = id;
      store->next = stores;
      stores = store;
   }
   gone = take(id, offset);
   pthread_mutex_unlock(&lock);
   drop_all(gone);
   info[0] = id;
   info[1] = offset;
   info[2] = shape.pitch;
   info[3] = shape.width;
   info[4] = shape.height;
   *found = true;
   return true;
}

/* The kext knows a surface's store: it made it. */
bool rdn_target_surface_buffer(uint32_t id, uint32_t offset, uint32_t row_bytes, uint32_t width, uint32_t height)
{
   return true;
}

void rdn_target_surface_gl(uint32_t id)
{
}

bool rdn_target_surface_acquire(uint32_t id)
{
   return false;
}

bool rdn_target_surface_init(uint32_t id, uint32_t offset, uint32_t row_bytes, uint32_t width, uint32_t height,
                             uint32_t old_offset, uint32_t old_row_bytes, uint32_t old_width, uint32_t old_height,
                             bool keep_old, bool *synced)
{
   return false;
}

static bool place_of(uint32_t id, struct AccelUserPlace *place)
{
   const uint64_t in[1] = { id };
   size_t size = sizeof(*place);

   return winsys && IOConnectCallMethod(accel_winsys_connection(winsys), kAccelSurfacePlace, in, 1, NULL, 0, NULL, NULL, place, &size) == KERN_SUCCESS;
}

/* The picture the window server keeps in its memory beside a surface's store; the kext tells it to nobody else. */
bool rdn_target_surface_backing(uint32_t id, void **address, uint32_t *stride, uint32_t *width, uint32_t *height)
{
   struct AccelUserPlace place;

   if (!place_of(id, &place) || !place.backing || place.backing > UINTPTR_MAX)
      return false;
   *address = (void *)(uintptr_t)place.backing;
   *stride = place.backingPitch;
   *width = place.width;
   *height = place.height;
   return true;
}

bool rdn_target_surface_backing_stale(uint32_t id)
{
   struct AccelUserPlace place;

   return place_of(id, &place) && place.backingStale;
}

/* The kext tells one surface's store at a time and no list. */
bool rdn_target_surface_snapshot(uint32_t (*list)[5], uint32_t max, uint32_t *count)
{
   *count = 0;
   return false;
}

uint32_t rdn_target_surface_list(uint32_t (*list)[5], uint32_t max)
{
   return 0;
}

/* bounds and rectangles as x, y, width, height on the screen */
bool rdn_target_surface_region(uint32_t id, int32_t bounds[4], int16_t (*rects)[4], uint32_t max, uint32_t *count)
{
   struct AccelUserPlace place;

   *count = 0;
   if (!place_of(id, &place))
      return false;
   bounds[0] = place.screenX;
   bounds[1] = place.screenY;
   bounds[2] = place.width;
   bounds[3] = place.height;
   *count = place.count;
   if (place.count <= kAccelPlaceRects)
      memcpy(rects, place.rects, MIN2(place.count, max) * sizeof(rects[0]));
   return true;
}

uint32_t rdn_target_surface_locked(void)
{
   return 0;
}

/* ---- the bundle's own pictures ---- */

bool rdn_target_vram_alloc(uint32_t bytes, uint32_t *offset)
{
   struct store *store;

   if (!winsys || !bytes || !(store = calloc(1, sizeof(*store))))
      return false;
   store->buffer = winsys->buffer_create(winsys, bytes, 4096, RADEON_DOMAIN_VRAM, 0);
   if (store->buffer && store->buffer->placement != RADEON_DOMAIN_VRAM)
      radeon_bo_reference(winsys, &store->buffer, NULL);
   if (!store->buffer) {
      free(store);
      return false;
   }
   *offset = store->offset = offset_of(accel_buffer_address(store->buffer));
   pthread_mutex_lock(&lock);
   store->next = stores;
   stores = store;
   pthread_mutex_unlock(&lock);
   return true;
}

bool rdn_target_vram_alloc_hidden(uint32_t bytes, uint32_t *offset)
{
   return rdn_target_vram_alloc(bytes, offset);
}

void rdn_target_vram_free(uint32_t offset)
{
   struct store **link, *store;

   pthread_mutex_lock(&lock);
   for (link = &stores; (store = *link) && (store->offset != offset || store->surface); link = &store->next) {}
   if (store)
      *link = store->next;
   pthread_mutex_unlock(&lock);
   if (store)
      drop(store);
}

/* Mapped pixels of 32 bits are the processor's words: the kext's window on video memory exchanges their bytes. */
void *rdn_target_vram_map(uint32_t offset)
{
   struct pb_buffer_lean *buffer = find(RDN_TARGET_VRAM_HANDLE, offset);
   void *at;

   if (!buffer)
      return NULL;
   at = winsys->buffer_map(winsys, buffer, NULL, PIPE_MAP_READ_WRITE);
   radeon_bo_reference(winsys, &buffer, NULL);
   return at;
}

/* no video decoder here */
bool rdn_target_uvd_epoch(uint32_t *epoch)
{
   return false;
}

bool rdn_target_uvd_reset(uint32_t *epoch)
{
   return false;
}

/* ---- the driver ---- */

struct pipe_screen *osmesa_create_screen(void)
{
   static const driOptionDescription known[] = {
#include "pipe-loader/driinfo_gallium.h"
#include "r300/driinfo_r300.h"
   };
   static driOptionCache info, options;
   static struct pipe_screen_config config = { .options = &options, .options_info = &info };
   struct pipe_screen *made;
   struct radeon_winsys *ws;

   /* The file is for a test that has to fail: every draw goes to the card as an empty one. */
   ws = accel_winsys_create(access("/tmp/r300gld.nodraw", F_OK) == 0);
   if (!ws)
      return NULL;
   driParseOptionInfo(&info, known, ARRAY_SIZE(known));
   driParseConfigFiles(&options, &info, &(driConfigFileParseParams){ .driverName = "r300" });
   made = r300_screen_create(ws, &config);
   if (!made) {
      ws->destroy(ws);
      return NULL;
   }
   accel_winsys_set_find(ws, find);
   winsys = ws;
   return made;
}
