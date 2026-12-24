/*
 * A winsys for Mesa's r300 driver over RadeonAccel.kext, in the place of the one that calls Linux's radeon driver.
 *
 * A buffer is one of the kext's, in the card's memory or in system memory that the card reaches, and is mapped once.  Its
 * number in a command stream is its place in the list that goes with the stream; the kext checks the stream, adds the
 * addresses and runs it.
 *
 * Byte order.  The driver is built big-endian and tells the card, for every texture, colour, depth and vertex buffer, how to
 * exchange the bytes of what it reads or writes over the bus.  That exchange is for system memory; the card's own memory has one
 * order, the card's.  So a processor's data goes through a buffer in system memory, and the driver is patched to map textures
 * in the card's memory in no other way.
 *
 * SPDX-License-Identifier: MIT
 */
#include "accel_winsys.h"

#include <IOKit/IOKitLib.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "AccelUser.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_atomic.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"
#include "winsys/radeon_winsys.h"

#define CS_DWORDS     (16 * 1024)
#define PAGE          4096
#define KEPT_BUFFERS  64                       /* that are free and may be used again, and their bytes together */
#define KEPT_BYTES    (32u << 20)
#define BUCKETS       256
#define WAIT_MS       10000

struct accel_bo {
   struct pb_buffer_lean base;
   uint32_t handle;
   uint32_t domain;                            /* kAccelUserVideo or kAccelUserSystem */
   uint64_t address;                           /* the card's */
   bool lent;                                  /* a surface's store or the screen: not to be used for anything else */
   void *cpu;                                  /* what the driver maps, once it was asked for */
   uint32_t used, written;                     /* the fence of the last stream that uses it, that writes to it */
   bool is_used, is_written;                   /* whether there was one */
   struct accel_bo *next;                      /* in the list of kept ones */
};

struct accel_winsys {
   struct radeon_winsys base;
   struct pipe_reference reference;
   io_connect_t connection;
   struct AccelUserInfo info;
   unsigned max_words;
   bool no_draw;
   pthread_mutex_t lock;                       /* of what follows */
   uint32_t passed;                            /* the newest fence known to have passed */
   struct accel_bo *kept;
   unsigned kept_count, streams, draws, refused, allocated;
   uint64_t kept_bytes, words;
   struct pb_buffer_lean *(*find)(unsigned handle, unsigned offset);
};

struct accel_cs_buffer {
   struct accel_bo *bo;
   bool written;
};

struct accel_cs {
   struct accel_winsys *ws;
   void (*flush)(void *ctx, unsigned flags, struct pipe_fence_handle **fence);
   void *flush_ctx;
   uint32_t *words;                            /* the driver's; what is submitted has the buffers before them */
   struct accel_cs_buffer *buffers;
   unsigned count, room;
   int bucket[BUCKETS];                        /* the last buffer whose handle falls there, or -1 */
   uint8_t *message;
   size_t message_size;
   uint32_t fence;                             /* of the last stream */
};

struct accel_fence {
   struct pipe_reference reference;
   uint32_t fence;
};

static struct accel_winsys *accel_winsys(struct radeon_winsys *ws)
{
   return (struct accel_winsys *)ws;
}

static struct accel_cs *accel_cs(struct radeon_cmdbuf *rcs)
{
   return rcs->priv;
}

static struct accel_bo *accel_bo(struct pb_buffer_lean *buf)
{
   return (struct accel_bo *)buf;
}

/* ---- the kext's calls ---- */

static kern_return_t call(struct accel_winsys *ws, uint32_t selector, const uint64_t *in, uint32_t in_count, uint64_t *out,
                          uint32_t out_count)
{
   return IOConnectCallMethod(ws->connection, selector, in, in_count, NULL, 0, out, out_count ? &out_count : NULL, NULL, NULL);
}

static bool get_info(struct accel_winsys *ws, struct AccelUserInfo *info)
{
   size_t size = sizeof(*info);

   memset(info, 0, size);
   return IOConnectCallMethod(ws->connection, kAccelGetInfo, NULL, 0, NULL, 0, NULL, NULL, info, &size) == KERN_SUCCESS;
}

/* Whether the card is past a fence; asks the kext only when what is known does not say so.  Waits when it may. */
static bool passed(struct accel_winsys *ws, uint32_t fence, uint64_t timeout_ns)
{
   struct AccelUserInfo info;
   uint64_t in[2], out[1];

   if ((int32_t)(p_atomic_read(&ws->passed) - fence) >= 0)
      return true;
   if (!timeout_ns) {
      if (!get_info(ws, &info))
         return false;
      p_atomic_set(&ws->passed, info.passed);
      return (int32_t)(info.passed - fence) >= 0;
   }
   in[0] = fence;
   in[1] = timeout_ns == OS_TIMEOUT_INFINITE ? WAIT_MS : MIN2(DIV_ROUND_UP(timeout_ns, 1000000), WAIT_MS);
   if (call(ws, kAccelWait, in, 2, out, 1) != KERN_SUCCESS) {
      if (timeout_ns == OS_TIMEOUT_INFINITE)
         fprintf(stderr, "r300 winsys: fence %u did not come back in %u ms\n", fence, WAIT_MS);
      return false;
   }
   p_atomic_set(&ws->passed, (uint32_t)out[0]);
   return true;
}

static bool idle(struct accel_winsys *ws, struct accel_bo *bo, bool for_writes_only, uint64_t timeout_ns)
{
   if (for_writes_only)
      return !bo->is_written || passed(ws, bo->written, timeout_ns);
   return !bo->is_used || passed(ws, bo->used, timeout_ns);
}

/* ---- buffers ---- */

static void bo_free(struct accel_winsys *ws, struct accel_bo *bo)
{
   const uint64_t in[1] = { bo->handle };

   call(ws, kAccelFree, in, 1, NULL, 0);       /* its place stays taken until the card is done with it */
   FREE(bo);
}

/* A kept buffer of about this size that the card is done with. */
static struct accel_bo *take_kept(struct accel_winsys *ws, uint64_t size, uint32_t domain, unsigned alignment_log2)
{
   struct accel_bo **link, *bo = NULL;

   pthread_mutex_lock(&ws->lock);
   for (link = &ws->kept; *link; link = &(*link)->next) {
      bo = *link;
      if (bo->domain == domain && bo->base.size >= size && bo->base.size <= size + size / 4 &&
          bo->base.alignment_log2 >= alignment_log2 && idle(ws, bo, false, 0)) {
         *link = bo->next;
         ws->kept_count--;
         ws->kept_bytes -= bo->base.size;
         break;
      }
      bo = NULL;
   }
   pthread_mutex_unlock(&ws->lock);
   return bo;
}

static void drop_kept(struct accel_winsys *ws)
{
   struct accel_bo *bo, *next;

   pthread_mutex_lock(&ws->lock);
   bo = ws->kept;
   ws->kept = NULL;
   ws->kept_count = 0;
   ws->kept_bytes = 0;
   pthread_mutex_unlock(&ws->lock);
   for (; bo; bo = next) {
      next = bo->next;
      bo_free(ws, bo);
   }
}

static bool allocate(struct accel_winsys *ws, struct accel_bo *bo, uint32_t domain, uint64_t size, uint64_t alignment)
{
   const uint64_t in[3] = { domain, size, alignment };
   uint64_t out[3];

   if (call(ws, kAccelAllocate, in, 3, out, 3) != KERN_SUCCESS)
      return false;
   bo->handle = (uint32_t)out[0];
   bo->address = out[1];
   bo->base.size = out[2];
   bo->domain = domain;
   p_atomic_inc(&ws->allocated);
   return true;
}

static struct pb_buffer_lean *buffer_create(struct radeon_winsys *rws, uint64_t size, unsigned alignment,
                                            enum radeon_bo_domain domain, enum radeon_bo_flag flags)
{
   struct accel_winsys *ws = accel_winsys(rws);
   const uint32_t first = domain & RADEON_DOMAIN_VRAM ? kAccelUserVideo : kAccelUserSystem;
   struct accel_bo *bo;

   size = align64(MAX2(size, 1), PAGE);
   alignment = MAX2(alignment, PAGE);
   bo = take_kept(ws, size, first, util_logbase2(alignment));
   if (!bo) {
      bo = CALLOC_STRUCT(accel_bo);
      if (!bo)
         return NULL;
      /* The exchange of bytes is set for every buffer, so one meant for the card's memory works in the system's too. */
      if (!allocate(ws, bo, first, size, alignment)) {
         drop_kept(ws);
         if (!allocate(ws, bo, first, size, alignment) &&
             (first == kAccelUserSystem || !allocate(ws, bo, kAccelUserSystem, size, alignment))) {
            FREE(bo);
            return NULL;
         }
      }
      bo->base.alignment_log2 = util_logbase2(alignment);
   }
   pipe_reference_init(&bo->base.reference, 1);
   bo->base.placement = bo->domain == kAccelUserVideo ? RADEON_DOMAIN_VRAM : RADEON_DOMAIN_GTT;
   bo->base.usage = flags;
   bo->next = NULL;
   return &bo->base;
}

static void buffer_destroy(struct radeon_winsys *rws, struct pb_buffer_lean *buf)
{
   struct accel_winsys *ws = accel_winsys(rws);
   struct accel_bo *bo = accel_bo(buf), **link, *old = NULL;

   if (bo->lent || bo->base.size > KEPT_BYTES / 4) {
      bo_free(ws, bo);
      return;
   }
   pthread_mutex_lock(&ws->lock);
   for (link = &ws->kept; *link; link = &(*link)->next) {}
   *link = bo;                                 /* the oldest stands first */
   bo->next = NULL;
   ws->kept_count++;
   ws->kept_bytes += bo->base.size;
   if (ws->kept_count > KEPT_BUFFERS || ws->kept_bytes > KEPT_BYTES) {
      old = ws->kept;
      ws->kept = old->next;
      ws->kept_count--;
      ws->kept_bytes -= old->base.size;
   }
   pthread_mutex_unlock(&ws->lock);
   if (old)
      bo_free(ws, old);
}

static int cs_lookup_buffer(struct radeon_cmdbuf *rcs, struct pb_buffer_lean *buf)
{
   struct accel_cs *cs = accel_cs(rcs);
   struct accel_bo *bo = accel_bo(buf);
   int i = cs->bucket[bo->handle % BUCKETS];

   if (i < 0 || cs->buffers[i].bo == bo)
      return i;
   for (i = cs->count - 1; i >= 0; i--) {
      if (cs->buffers[i].bo == bo)
         break;
   }
   return i;
}

static void *buffer_map(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct radeon_cmdbuf *rcs,
                        enum pipe_map_flags usage)
{
   struct accel_winsys *ws = accel_winsys(rws);
   struct accel_bo *bo = accel_bo(buf);

   if (!(usage & PIPE_MAP_UNSYNCHRONIZED)) {
      const bool reads = !(usage & PIPE_MAP_WRITE);
      const int i = rcs ? cs_lookup_buffer(rcs, buf) : -1;

      if (i >= 0 && (!reads || accel_cs(rcs)->buffers[i].written)) {
         accel_cs(rcs)->flush(accel_cs(rcs)->flush_ctx, RADEON_FLUSH_START_NEXT_GFX_IB_NOW, NULL);
         if (usage & PIPE_MAP_DONTBLOCK)
            return NULL;
      }
      if (!idle(ws, bo, reads, usage & PIPE_MAP_DONTBLOCK ? 0 : OS_TIMEOUT_INFINITE))
         return NULL;
   }
   if (!bo->cpu) {
      const uint64_t in[1] = { bo->handle };
      uint64_t out[2];

      if (call(ws, kAccelMap, in, 1, out, 2) != KERN_SUCCESS)
         return NULL;
      bo->cpu = (void *)(uintptr_t)out[0];     /* the same one when two threads ask */
   }
   return bo->cpu;
}

static bool buffer_wait(struct radeon_winsys *rws, struct pb_buffer_lean *buf, uint64_t timeout, unsigned usage)
{
   return idle(accel_winsys(rws), accel_bo(buf), !(usage & RADEON_USAGE_WRITE), timeout);
}

/* The layout goes with a buffer to other programs; a buffer from outside is a plain one. */
static void buffer_get_metadata(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct radeon_bo_metadata *md,
                                struct radeon_surf *surf)
{
   memset(md, 0, sizeof(*md));
   md->u.legacy.microtile = RADEON_LAYOUT_LINEAR;
   md->u.legacy.macrotile = RADEON_LAYOUT_LINEAR;
}

static void buffer_set_metadata(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct radeon_bo_metadata *md,
                                const struct radeon_surf *surf)
{
}

static struct pb_buffer_lean *buffer_from_handle(struct radeon_winsys *rws, struct winsys_handle *handle,
                                                 unsigned vm_alignment, bool is_prime_linear_buffer)
{
   struct accel_winsys *ws = accel_winsys(rws);

   return ws->find ? ws->find(handle->handle, handle->offset) : NULL;
}

static bool buffer_get_handle(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct winsys_handle *handle)
{
   return false;
}

/* ---- the command stream ---- */

static struct radeon_winsys_ctx *ctx_create(struct radeon_winsys *rws, unsigned flags)
{
   return (struct radeon_winsys_ctx *)rws;
}

static void ctx_destroy(struct radeon_winsys_ctx *ctx)
{
}

static bool cs_create(struct radeon_cmdbuf *rcs, struct radeon_winsys_ctx *ctx, enum amd_ip_type type,
                      void (*flush)(void *ctx, unsigned flags, struct pipe_fence_handle **fence), void *flush_ctx)
{
   struct accel_cs *cs = CALLOC_STRUCT(accel_cs);

   memset(rcs, 0, sizeof(*rcs));
   if (!cs)
      return false;
   cs->ws = (struct accel_winsys *)ctx;
   cs->flush = flush;
   cs->flush_ctx = flush_ctx;
   cs->words = malloc(cs->ws->max_words * 4);
   if (!cs->words) {
      FREE(cs);
      return false;
   }
   memset(cs->bucket, 0xff, sizeof(cs->bucket));
   rcs->current.buf = cs->words;
   rcs->current.max_dw = cs->ws->max_words - 8;         /* room to fill the stream up to 8 dwords */
   rcs->priv = cs;
   return true;
}

static void cs_forget_buffers(struct accel_cs *cs)
{
   for (unsigned i = 0; i < cs->count; i++) {
      struct pb_buffer_lean *buf = &cs->buffers[i].bo->base;
      radeon_bo_reference(&cs->ws->base, &buf, NULL);
   }
   if (cs->count)
      memset(cs->bucket, 0xff, sizeof(cs->bucket));
   cs->count = 0;
}

static void cs_destroy(struct radeon_cmdbuf *rcs)
{
   struct accel_cs *cs = accel_cs(rcs);

   if (cs) {
      cs_forget_buffers(cs);
      free(cs->buffers);
      free(cs->message);
      free(cs->words);
      FREE(cs);
      rcs->priv = NULL;
   }
}

static unsigned cs_add_buffer(struct radeon_cmdbuf *rcs, struct pb_buffer_lean *buf, unsigned usage,
                              enum radeon_bo_domain domain)
{
   struct accel_cs *cs = accel_cs(rcs);
   int i = cs_lookup_buffer(rcs, buf);

   if (i < 0) {
      if (cs->count == cs->room) {
         const unsigned room = 2 * cs->room + 64;
         struct accel_cs_buffer *more = realloc(cs->buffers, room * sizeof(*more));
         if (!more)
            abort();                           /* the interface has no way to say so */
         cs->buffers = more;
         cs->room = room;
      }
      i = cs->count++;
      p_atomic_inc(&buf->reference.count);
      cs->buffers[i].bo = accel_bo(buf);
      cs->buffers[i].written = false;
      cs->bucket[accel_bo(buf)->handle % BUCKETS] = i;
   }
   if (usage & RADEON_USAGE_WRITE)
      cs->buffers[i].written = true;
   return i;
}

/* A buffer keeps its place, so whatever could be created fits; only the list has an end. */
static bool cs_validate(struct radeon_cmdbuf *rcs)
{
   struct accel_cs *cs = accel_cs(rcs);

   if (cs->count <= kAccelMaxBuffers)
      return true;
   if (rcs->current.cdw)
      cs->flush(cs->flush_ctx, RADEON_FLUSH_ASYNC_START_NEXT_GFX_IB_NOW, NULL);
   else
      cs_forget_buffers(cs);
   return false;
}

static bool cs_check_space(struct radeon_cmdbuf *rcs, unsigned dw)
{
   return rcs->current.max_dw - rcs->current.cdw >= dw;
}

static bool cs_is_buffer_referenced(struct radeon_cmdbuf *rcs, struct pb_buffer_lean *buf, unsigned usage)
{
   const int i = cs_lookup_buffer(rcs, buf);

   if (i < 0)
      return false;
   return usage & RADEON_USAGE_WRITE ? true : accel_cs(rcs)->buffers[i].written;
}

/* Memory on the chip for compressed depth and colour: the kext lends it to nobody. */
static bool cs_request_feature(struct radeon_cmdbuf *rcs, enum radeon_feature_id id, bool enable)
{
   return false;
}

/* Counts the packets that draw and, for the control, makes them empty ones. */
static unsigned walk_draws(uint32_t *words, unsigned count, bool no_draw)
{
   unsigned draws = 0, n;

   for (unsigned at = 0; at < count; at += 1 + n) {
      const uint32_t header = words[at], op = header >> 8 & 0xff;

      n = header >> 30 == 2 ? 0 : (header >> 16 & 0x3fff) + 1;
      if (header >> 30 != 3 || ((op < 0x28 || op > 0x2a) && (op < 0x34 || op > 0x36)))
         continue;
      draws++;
      if (no_draw && at + n < count) {
         for (unsigned i = 0; i <= n; i++)
            words[at + i] = 0x80000000;
      }
   }
   return draws;
}

static bool submit(struct accel_cs *cs, unsigned count)
{
   struct accel_winsys *ws = cs->ws;
   const size_t size = sizeof(struct AccelUserSubmit) + cs->count * sizeof(struct AccelUserBuffer) + count * 4;
   struct AccelUserSubmit *head;
   struct AccelUserBuffer *named;
   uint64_t fence;
   uint32_t one = 1;
   kern_return_t result;

   if (cs->message_size < size) {
      free(cs->message);
      cs->message = malloc(size);
      cs->message_size = cs->message ? size : 0;
      if (!cs->message)
         return false;
   }
   head = (struct AccelUserSubmit *)cs->message;
   *head = (struct AccelUserSubmit){ .version = kAccelUserVersion, .buffers = cs->count, .words = count };
   named = (struct AccelUserBuffer *)(head + 1);
   for (unsigned i = 0; i < cs->count; i++)
      named[i] = (struct AccelUserBuffer){ .handle = cs->buffers[i].bo->handle };
   memcpy(named + cs->count, cs->words, count * 4);
   result = IOConnectCallMethod(ws->connection, kAccelSubmit, NULL, 0, cs->message, size, &fence, &one, NULL, NULL);
   if (result != KERN_SUCCESS) {
      uint64_t at = 0;
      char why[64] = "";
      size_t length = sizeof(why);

      one = 1;
      IOConnectCallMethod(ws->connection, kAccelRefusal, NULL, 0, NULL, 0, &at, &one, why, &length);
      fprintf(stderr, "r300 winsys: a stream of %u words and %u buffers was refused (%#x) at word %u: %.64s\n", count,
              cs->count, result, (unsigned)at, why);
      if (getenv("R300_DUMP")) {
         for (unsigned i = 0; i < count; i++)
            fprintf(stderr, "%s%08x%s", i % 8 ? " " : "", cs->words[i], i % 8 == 7 || i + 1 == count ? "\n" : "");
      }
      return false;
   }
   cs->fence = (uint32_t)fence;
   for (unsigned i = 0; i < cs->count; i++) {
      struct accel_bo *bo = cs->buffers[i].bo;
      bo->used = cs->fence;
      bo->is_used = true;
      if (cs->buffers[i].written) {
         bo->written = cs->fence;
         bo->is_written = true;
      }
   }
   return true;
}

static int cs_flush(struct radeon_cmdbuf *rcs, unsigned flags, struct pipe_fence_handle **fence)
{
   struct accel_cs *cs = accel_cs(rcs);
   struct accel_winsys *ws = cs->ws;
   unsigned count = rcs->current.cdw, draws;
   int result = 0;

   if (count) {
      assert(count <= rcs->current.max_dw);
      while (count % 8)
         cs->words[count++] = 0x80000000;
      draws = walk_draws(cs->words, count, ws->no_draw);
      if (!submit(cs, count)) {
         result = -1;
         p_atomic_inc(&ws->refused);
      }
      pthread_mutex_lock(&ws->lock);
      ws->streams++;
      ws->draws += draws;
      ws->words += count;
      pthread_mutex_unlock(&ws->lock);
   }
   cs_forget_buffers(cs);
   rcs->current.cdw = 0;
   rcs->used_vram_kb = rcs->used_gart_kb = 0;
   if (fence) {
      struct accel_fence *f = CALLOC_STRUCT(accel_fence);
      if (f) {
         pipe_reference_init(&f->reference, 1);
         f->fence = cs->fence;
      }
      ws->base.fence_reference(&ws->base, fence, NULL);
      *fence = (struct pipe_fence_handle *)f;
   }
   return result;
}

static bool fence_wait(struct radeon_winsys *rws, struct pipe_fence_handle *fence, uint64_t timeout)
{
   const uint32_t number = ((struct accel_fence *)fence)->fence;

   return !number || passed(accel_winsys(rws), number, timeout);
}

static void fence_reference(struct radeon_winsys *rws, struct pipe_fence_handle **to, struct pipe_fence_handle *from)
{
   struct accel_fence *old = (struct accel_fence *)*to, *new = (struct accel_fence *)from;

   if (pipe_reference(old ? &old->reference : NULL, new ? &new->reference : NULL))
      FREE(old);
   *to = from;
}

/* ---- the card as the driver sees it ---- */

static void query_info(struct radeon_winsys *rws, struct radeon_info *info)
{
   const struct accel_winsys *ws = accel_winsys(rws);

   memset(info, 0, sizeof(*info));
   info->pci_id = 0x4e44;                      /* the Radeon 9700, the one chip the kext knows */
   info->r300_num_gb_pipes = 2;                /* Linux, r300_gpu_init: an R300 has two */
   info->r300_num_z_pipes = 1;
   info->gart_page_size = 4096;
   info->vram_size_kb = ws->info.videoSize / 1024;
   info->vram_vis_size_kb = ws->info.windowSize / 1024;
   info->gart_size_kb = ws->info.systemSize / 1024;
   info->has_dedicated_vram = true;
   info->drm_major = 2;                        /* the interface of Linux's radeon driver, which this stands for */
   info->drm_minor = 50;
}

static uint64_t query_value(struct radeon_winsys *rws, enum radeon_value_id value)
{
   return 0;
}

static int get_fd(struct radeon_winsys *rws)
{
   return -1;
}

static bool unref(struct radeon_winsys *rws)
{
   return pipe_reference(&accel_winsys(rws)->reference, NULL);
}

static void destroy(struct radeon_winsys *rws)
{
   struct accel_winsys *ws = accel_winsys(rws);

   drop_kept(ws);
   IOServiceClose(ws->connection);
   pthread_mutex_destroy(&ws->lock);
   FREE(ws);
}

struct radeon_winsys *accel_winsys_create(bool no_draw)
{
   struct accel_winsys *ws = CALLOC_STRUCT(accel_winsys);
   kern_return_t result;
   io_service_t service;

   if (!ws)
      return NULL;
   service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(kAccelServiceClass));
   if (!service) {
      fprintf(stderr, "r300 winsys: no " kAccelServiceClass "\n");
      FREE(ws);
      return NULL;
   }
   result = IOServiceOpen(service, mach_task_self(), kAccelClientType, &ws->connection);
   IOObjectRelease(service);
   if (result != KERN_SUCCESS || !get_info(ws, &ws->info) || ws->info.version != kAccelUserVersion) {
      fprintf(stderr, "r300 winsys: " kAccelServiceClass " gives no connection (%#x), or one of version %u, not %u\n", result,
              ws->info.version, kAccelUserVersion);
      if (result == KERN_SUCCESS)
         IOServiceClose(ws->connection);
      FREE(ws);
      return NULL;
   }
   ws->passed = ws->info.passed;
   ws->max_words = MIN2(ws->info.maxWords, CS_DWORDS) & ~7u;
   ws->no_draw = no_draw;
   pthread_mutex_init(&ws->lock, NULL);
   pipe_reference_init(&ws->reference, 1);
   ws->base.unref = unref;
   ws->base.destroy = destroy;
   ws->base.get_fd = get_fd;
   ws->base.query_info = query_info;
   ws->base.query_value = query_value;
   ws->base.buffer_create = buffer_create;
   ws->base.buffer_destroy = buffer_destroy;
   ws->base.buffer_map = buffer_map;
   ws->base.buffer_wait = buffer_wait;
   ws->base.buffer_get_metadata = buffer_get_metadata;
   ws->base.buffer_set_metadata = buffer_set_metadata;
   ws->base.buffer_from_handle = buffer_from_handle;
   ws->base.buffer_get_handle = buffer_get_handle;
   ws->base.ctx_create = ctx_create;
   ws->base.ctx_destroy = ctx_destroy;
   ws->base.cs_create = cs_create;
   ws->base.cs_destroy = cs_destroy;
   ws->base.cs_add_buffer = cs_add_buffer;
   ws->base.cs_lookup_buffer = cs_lookup_buffer;
   ws->base.cs_validate = cs_validate;
   ws->base.cs_check_space = cs_check_space;
   ws->base.cs_flush = cs_flush;
   ws->base.cs_is_buffer_referenced = cs_is_buffer_referenced;
   ws->base.cs_request_feature = cs_request_feature;
   ws->base.fence_wait = fence_wait;
   ws->base.fence_reference = fence_reference;
   return &ws->base;
}

void accel_winsys_report(struct radeon_winsys *rws)
{
   const struct accel_winsys *ws = accel_winsys(rws);

   printf("streams %u, dwords %llu, draws %u%s, refused %u, buffers allocated %u, kept %u\n", ws->streams,
          (unsigned long long)ws->words, ws->draws, ws->no_draw ? " (made empty)" : "", ws->refused, ws->allocated,
          ws->kept_count);
}

unsigned accel_winsys_refused(struct radeon_winsys *rws)
{
   return accel_winsys(rws)->refused;
}

unsigned accel_winsys_connection(struct radeon_winsys *rws)
{
   return accel_winsys(rws)->connection;
}

uint32_t accel_buffer_handle(struct pb_buffer_lean *buf)
{
   return accel_bo(buf)->handle;
}

uint64_t accel_buffer_address(struct pb_buffer_lean *buf)
{
   return accel_bo(buf)->address;
}

uint64_t accel_winsys_video_base(struct radeon_winsys *rws)
{
   return accel_winsys(rws)->info.videoBase;
}

struct pb_buffer_lean *accel_buffer_lent(struct radeon_winsys *rws, uint32_t handle, uint64_t address, uint64_t size)
{
   struct accel_bo *bo = CALLOC_STRUCT(accel_bo);

   if (!bo)
      return NULL;
   bo->handle = handle;
   bo->address = address;
   bo->domain = kAccelUserVideo;
   bo->lent = true;
   bo->base.size = size;
   bo->base.alignment_log2 = util_logbase2(PAGE);
   bo->base.placement = RADEON_DOMAIN_VRAM;
   pipe_reference_init(&bo->base.reference, 1);
   return &bo->base;
}

void accel_winsys_set_find(struct radeon_winsys *rws, struct pb_buffer_lean *(*find)(unsigned handle, unsigned offset))
{
   accel_winsys(rws)->find = find;
}
