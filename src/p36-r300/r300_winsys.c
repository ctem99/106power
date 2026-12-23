/*
 * A winsys for Mesa's r300 driver that writes to the Radeon 9700 of QEMU over qtest (card.c), in the place of the one that
 * calls Linux's radeon driver.
 *
 * A buffer has its place in the card's memory from its creation to its end, and a copy in this process, which is what the
 * driver maps.  At a flush the command stream is walked as r300_packet0_check and r300_packet3_check of Linux do
 * (drivers/gpu/drm/radeon/r300.c): a register or packet that takes an address is followed by an empty packet whose dword is
 * the buffer's index times 4, and the buffer's place is added to the address.  The changed parts of the buffers are written,
 * then the stream runs, and the winsys waits for its fence.  Of a buffer the card has drawn into, the copy is read back when
 * the driver maps it.
 *
 * Byte order.  The driver is built little-endian here, and so writes its buffers.  The card's memory in QEMU holds what a
 * big-endian processor sees through the first aperture: elements of 32 bits and more as dwords with the highest byte first,
 * of 16 bits as halfwords with the highest byte first.  So a texture, a colour or a depth buffer is turned by the size of
 * its elements, which the stream's format registers give; vertices and indices are read as they lie (VC_SWAP is "none").
 *
 * SPDX-License-Identifier: MIT
 */
#include "r300_winsys.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "card.h"
#include "util/macros.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"
#include "util/vma.h"
#include "winsys/radeon_winsys.h"

#define CS_DWORDS   (16 * 1024)
#define PART        4096          /* a buffer is compared and written in parts of this size */
#define VRAM_FIRST  0x00100000u

/* Registers, by AMD's R3xx 3D Register Reference Guide and Linux's r300_reg.h. */
enum {
   RB3D_AARESOLVE_OFFSET = 0x4e80, RB3D_COLOROFFSET0 = 0x4e28, RB3D_COLORPITCH0 = 0x4e38, RB3D_CCTL = 0x4e00,
   ZB_FORMAT = 0x4f10, ZB_DEPTHOFFSET = 0x4f20, ZB_DEPTHPITCH = 0x4f24, ZB_ZPASS_ADDR = 0x4f5c,
   TX_ENABLE = 0x4104, TX_FORMAT1_0 = 0x44c0, TX_OFFSET_0 = 0x4540,
};
/* Packets of type 3, by their number in the header's bits 15:8. */
enum {
   P3_NOP = 0x10, P3_DRAW_VBUF = 0x28, P3_DRAW_IMMD = 0x29, P3_DRAW_INDX = 0x2a, P3_LOAD_VBPNTR = 0x2f,
   P3_CLEAR_ZMASK = 0x32, P3_INDX_BUFFER = 0x33, P3_DRAW_VBUF_2 = 0x34, P3_DRAW_IMMD_2 = 0x35, P3_DRAW_INDX_2 = 0x36,
   P3_CLEAR_HIZ = 0x37, P3_CLEAR_CMASK = 0x38,
};

/* How the elements of a buffer lie in the card's memory. */
enum order { ORDER_NONE, ORDER_BYTES, ORDER_16, ORDER_32 };

struct model_bo {
   struct pb_buffer_lean base;
   uint8_t *cpu;                  /* what the driver maps */
   uint8_t *card;                 /* what the card's memory held of it when it was last written or read, unturned */
   uint32_t place;
   enum order order;              /* ORDER_NONE: nothing of it is in the card's memory yet */
   bool drawn;                    /* the card has written to it since `cpu` was read */
   bool in_cs, in_cs_written;
};

struct model_winsys {
   struct radeon_winsys base;
   struct util_vma_heap vram;
   struct pipe_reference reference;
   bool no_draw;
   unsigned streams, draws, uploads;
   uint64_t dwords, bytes_up, bytes_down;
};

struct model_cs {
   struct model_winsys *ws;
   void (*flush)(void *ctx, unsigned flags, struct pipe_fence_handle **fence);
   void *flush_ctx;
   uint32_t buf[CS_DWORDS];
   struct model_bo **bos;
   unsigned count, room;
};

/* A flush waits for the card, so a fence that a caller holds has always been reached. */
struct model_fence {
   struct pipe_reference reference;
};

static _Noreturn void fail(const char *format, ...)
{
   va_list args;

   fputs("r300 winsys: ", stderr);
   va_start(args, format);
   vfprintf(stderr, format, args);
   va_end(args);
   fputc('\n', stderr);
   exit(2);
}

static struct model_winsys *model_winsys(struct radeon_winsys *ws)
{
   return (struct model_winsys *)ws;
}

static struct model_cs *model_cs(struct radeon_cmdbuf *rcs)
{
   return rcs->priv;
}

/* ---- buffers ---- */

static struct pb_buffer_lean *buffer_create(struct radeon_winsys *rws, uint64_t size, unsigned alignment,
                                            enum radeon_bo_domain domain, enum radeon_bo_flag flags)
{
   struct model_winsys *ws = model_winsys(rws);
   struct model_bo *bo = CALLOC_STRUCT(model_bo);

   if (!bo)
      return NULL;
   size = align64(size, PART);
   alignment = MAX2(alignment, PART);
   pipe_reference_init(&bo->base.reference, 1);
   bo->base.placement = domain;
   bo->base.alignment_log2 = util_logbase2(alignment);
   bo->base.usage = flags;
   bo->base.size = size;
   bo->cpu = calloc(1, size);
   bo->card = calloc(1, size);
   bo->place = util_vma_heap_alloc(&ws->vram, size, alignment);
   if (!bo->cpu || !bo->card || !bo->place) {
      if (bo->place)
         util_vma_heap_free(&ws->vram, bo->place, size);
      free(bo->cpu);
      free(bo->card);
      FREE(bo);
      return NULL;
   }
   return &bo->base;
}

static void buffer_destroy(struct radeon_winsys *rws, struct pb_buffer_lean *buf)
{
   struct model_bo *bo = (struct model_bo *)buf;

   util_vma_heap_free(&model_winsys(rws)->vram, bo->place, bo->base.size);
   free(bo->cpu);
   free(bo->card);
   FREE(bo);
}

/* Between the driver's order and that of the card's memory; its own inverse. */
static void turn(uint8_t *to, const uint8_t *from, size_t size, enum order order)
{
   const unsigned flip = order == ORDER_32 ? 3 : order == ORDER_16 ? 1 : 0;

   for (size_t i = 0; i < size; i++)
      to[i] = from[i ^ flip];
}

static void read_back(struct model_winsys *ws, struct model_bo *bo)
{
   uint8_t *raw;

   if (!bo->drawn)
      return;
   raw = malloc(bo->base.size);
   if (!raw)
      fail("no memory");
   card_read_vram(bo->place, raw, bo->base.size);
   turn(bo->card, raw, bo->base.size, bo->order);
   memcpy(bo->cpu, bo->card, bo->base.size);
   free(raw);
   bo->drawn = false;
   ws->bytes_down += bo->base.size;
}

/* Brings the card's memory up to what the driver has written, in the order the stream needs. */
static void upload(struct model_winsys *ws, struct model_bo *bo, enum order order)
{
   const bool whole = bo->order != order;
   uint8_t *raw;

   if (whole)
      read_back(ws, bo);
   bo->order = order;
   raw = malloc(bo->base.size);
   if (!raw)
      fail("no memory");
   for (size_t at = 0, end; at < bo->base.size; at = end) {
      end = at + PART;
      if (!whole && !memcmp(bo->cpu + at, bo->card + at, PART))
         continue;
      while (end < bo->base.size && (whole || memcmp(bo->cpu + end, bo->card + end, PART)))
         end += PART;
      memcpy(bo->card + at, bo->cpu + at, end - at);
      turn(raw, bo->cpu + at, end - at, order);
      card_write_vram(bo->place + at, raw, end - at);
      ws->uploads++;
      ws->bytes_up += end - at;
   }
   free(raw);
}

static void *buffer_map(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct radeon_cmdbuf *rcs,
                        enum pipe_map_flags usage)
{
   struct model_bo *bo = (struct model_bo *)buf;

   if (!(usage & PIPE_MAP_UNSYNCHRONIZED) && rcs &&
       (usage & PIPE_MAP_WRITE ? bo->in_cs : bo->in_cs_written))
      model_cs(rcs)->flush(model_cs(rcs)->flush_ctx, RADEON_FLUSH_START_NEXT_GFX_IB_NOW, NULL);
   read_back(model_winsys(rws), bo);
   return bo->cpu;
}

static bool buffer_wait(struct radeon_winsys *rws, struct pb_buffer_lean *buf, uint64_t timeout, unsigned usage)
{
   return true;
}

static void buffer_get_metadata(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct radeon_bo_metadata *md,
                                struct radeon_surf *surf)
{
   fail("a buffer from outside is asked for its layout");
}

/* The layout goes with the buffer to other programs; there are none. */
static void buffer_set_metadata(struct radeon_winsys *rws, struct pb_buffer_lean *buf, struct radeon_bo_metadata *md,
                                const struct radeon_surf *surf)
{
}

static struct pb_buffer_lean *buffer_from_handle(struct radeon_winsys *rws, struct winsys_handle *handle,
                                                 unsigned vm_alignment, bool is_prime_linear_buffer)
{
   return NULL;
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
   struct model_cs *cs = CALLOC_STRUCT(model_cs);

   if (!cs)
      return false;
   cs->ws = (struct model_winsys *)ctx;
   cs->flush = flush;
   cs->flush_ctx = flush_ctx;
   memset(rcs, 0, sizeof(*rcs));
   rcs->current.buf = cs->buf;
   rcs->current.max_dw = CS_DWORDS - 8;          /* room to fill the stream up to 8 dwords */
   rcs->priv = cs;
   return true;
}

static void cs_forget_buffers(struct model_cs *cs)
{
   for (unsigned i = 0; i < cs->count; i++) {
      struct pb_buffer_lean *buf = &cs->bos[i]->base;
      cs->bos[i]->in_cs = cs->bos[i]->in_cs_written = false;
      radeon_bo_reference(&cs->ws->base, &buf, NULL);
   }
   cs->count = 0;
}

static void cs_destroy(struct radeon_cmdbuf *rcs)
{
   struct model_cs *cs = model_cs(rcs);

   if (cs) {
      cs_forget_buffers(cs);
      free(cs->bos);
      FREE(cs);
      rcs->priv = NULL;
   }
}

static int cs_lookup_buffer(struct radeon_cmdbuf *rcs, struct pb_buffer_lean *buf)
{
   struct model_cs *cs = model_cs(rcs);

   for (unsigned i = 0; i < cs->count; i++) {
      if (&cs->bos[i]->base == buf)
         return i;
   }
   return -1;
}

static unsigned cs_add_buffer(struct radeon_cmdbuf *rcs, struct pb_buffer_lean *buf, unsigned usage,
                              enum radeon_bo_domain domain)
{
   struct model_cs *cs = model_cs(rcs);
   struct model_bo *bo = (struct model_bo *)buf;
   int i = cs_lookup_buffer(rcs, buf);

   if (i < 0) {
      if (cs->count == cs->room) {
         cs->room = 2 * cs->room + 64;
         cs->bos = realloc(cs->bos, cs->room * sizeof(cs->bos[0]));
         if (!cs->bos)
            fail("no memory");
      }
      i = cs->count++;
      p_atomic_inc(&buf->reference.count);
      cs->bos[i] = bo;
      bo->in_cs = true;
   }
   if (usage & RADEON_USAGE_WRITE)
      bo->in_cs_written = true;
   return i;
}

/* A buffer keeps its place, so whatever could be created fits. */
static bool cs_validate(struct radeon_cmdbuf *rcs)
{
   return true;
}

static bool cs_check_space(struct radeon_cmdbuf *rcs, unsigned dw)
{
   return rcs->current.max_dw - rcs->current.cdw >= dw;
}

static bool cs_is_buffer_referenced(struct radeon_cmdbuf *rcs, struct pb_buffer_lean *buf, unsigned usage)
{
   struct model_bo *bo = (struct model_bo *)buf;

   if (cs_lookup_buffer(rcs, buf) < 0)
      return false;
   return !(usage & RADEON_USAGE_READ) && (usage & RADEON_USAGE_WRITE) ? bo->in_cs_written : true;
}

/* Memory on the chip for compressed depth and colour: Linux lends it to one program at a time, this winsys to none. */
static bool cs_request_feature(struct radeon_cmdbuf *rcs, enum radeon_feature_id id, bool enable)
{
   return false;
}

/* What the walk knows of the stream so far. */
struct walk {
   struct model_cs *cs;
   uint32_t *dw;
   unsigned count, at;                                   /* at: the first dword after the packet being read */
   uint32_t color_pitch[4], tx_format1[16], tx_enable, zb_format;
   struct model_bo *color[4], *depth, *texture[16];
   enum order *order;                                    /* of each buffer of the stream */
};

/* The buffer of the next address of this packet. */
static struct model_bo *next_buffer(struct walk *w, const char *what)
{
   uint32_t index;

   if (w->at + 2 > w->count || w->dw[w->at] != (3u << 30 | P3_NOP << 8))
      fail("no buffer after %s, dword %u", what, w->at);
   index = w->dw[w->at + 1] / 4;
   if (w->dw[w->at + 1] % 4 || index >= w->cs->count)
      fail("%s names buffer %u of %u", what, w->dw[w->at + 1], w->cs->count);
   w->at += 2;
   return w->cs->bos[index];
}

static void need_order(struct walk *w, struct model_bo *bo, enum order order, const char *what)
{
   for (unsigned i = 0; i < w->cs->count; i++) {
      if (w->cs->bos[i] != bo)
         continue;
      if (w->order[i] != ORDER_NONE && w->order[i] != order)
         fail("one stream uses a buffer of %llu bytes in two orders, the second as %s",
              (unsigned long long)bo->base.size, what);
      w->order[i] = order;
      return;
   }
}

static enum order color_order(uint32_t pitch)
{
   switch (pitch >> 21 & 15) {
   case 9: case 11: case 12:
      return ORDER_BYTES;
   case 3: case 4: case 13: case 15:
      return ORDER_16;
   case 6: case 7: case 10:
      return ORDER_32;
   }
   fail("colour format %u", pitch >> 21 & 15);
}

static enum order texture_order(uint32_t format1)
{
   switch (format1 & 31) {
   case 0x00: case 0x02: case 0x05:                                            /* X8, Y4X4, Z3Y3X2 */
      return ORDER_BYTES;
   case 0x01: case 0x03: case 0x06: case 0x07: case 0x0a: case 0x0b: case 0x18: /* X16 ... W1Z5Y5X5, FL_I16 */
      return ORDER_16;
   case 0x04: case 0x08: case 0x09: case 0x0c: case 0x0d: case 0x0e:           /* Y16X16 ... W16Z16Y16X16 */
   case 0x17: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: /* X24Y8, FL_I16A16 ... W24_FP */
      return ORDER_32;
   }
   fail("texture format %#x is not handled", format1 & 31);
}

/* Before a draw: which buffers it uses, and how. */
static void draw_buffers(struct walk *w)
{
   for (unsigned i = 0; i < 4; i++) {
      if (w->color[i])
         need_order(w, w->color[i], color_order(w->color_pitch[i]), "a colour buffer");
   }
   for (unsigned i = 0; i < 16; i++) {
      if (w->texture[i] && w->tx_enable >> i & 1)
         need_order(w, w->texture[i], texture_order(w->tx_format1[i]), "a texture");
   }
   if (w->depth)
      need_order(w, w->depth, (w->zb_format & 15) == 2 ? ORDER_32 : ORDER_16, "a depth buffer");
}

static void walk_register(struct walk *w, uint32_t reg, uint32_t *value)
{
   struct model_bo *bo;

   if (reg >= RB3D_COLOROFFSET0 && reg < RB3D_COLOROFFSET0 + 16) {
      w->color[(reg - RB3D_COLOROFFSET0) / 4] = bo = next_buffer(w, "RB3D_COLOROFFSET");
      *value += bo->place;
   } else if (reg >= RB3D_COLORPITCH0 && reg < RB3D_COLORPITCH0 + 16) {
      w->color_pitch[(reg - RB3D_COLORPITCH0) / 4] = *value;
   } else if (reg >= TX_FORMAT1_0 && reg < TX_FORMAT1_0 + 64) {
      w->tx_format1[(reg - TX_FORMAT1_0) / 4] = *value;
   } else if (reg >= TX_OFFSET_0 && reg < TX_OFFSET_0 + 64) {
      w->texture[(reg - TX_OFFSET_0) / 4] = bo = next_buffer(w, "TX_OFFSET");
      *value += bo->place;                               /* the low bits are the tiling and stay */
   } else if (reg == TX_ENABLE) {
      w->tx_enable = *value;
   } else if (reg == ZB_FORMAT) {
      w->zb_format = *value;
   } else if (reg == ZB_DEPTHOFFSET) {
      w->depth = bo = next_buffer(w, "ZB_DEPTHOFFSET");
      *value += bo->place;
   } else if (reg == ZB_ZPASS_ADDR) {
      bo = next_buffer(w, "ZB_ZPASS_ADDR");
      need_order(w, bo, ORDER_BYTES, "a query's result");
      *value += bo->place;
   } else if (reg == RB3D_AARESOLVE_OFFSET) {
      fail("resolving multisampled pictures is not handled");
   }
}

static void walk_packet3(struct walk *w, uint32_t *header, unsigned count)
{
   uint32_t *body = header + 1;
   struct model_bo *bo;

   switch (*header >> 8 & 0xff) {
   case P3_LOAD_VBPNTR: {
      const unsigned arrays = body[0] & 31;
      for (unsigned i = 0; i < arrays; i++) {            /* two arrays share the dword before their addresses */
         const unsigned address = 1 + i / 2 * 3 + 1 + i % 2;
         if (address >= count)
            fail("%u vertex arrays in %u dwords", arrays, count);
         bo = next_buffer(w, "3D_LOAD_VBPNTR");
         need_order(w, bo, ORDER_BYTES, "vertices");
         body[address] += bo->place;
      }
      break;
   }
   case P3_INDX_BUFFER:
      bo = next_buffer(w, "INDX_BUFFER");
      need_order(w, bo, ORDER_BYTES, "indices");
      body[1] += bo->place;
      break;
   case P3_DRAW_VBUF: case P3_DRAW_IMMD: case P3_DRAW_INDX:
   case P3_DRAW_VBUF_2: case P3_DRAW_IMMD_2: case P3_DRAW_INDX_2:
      draw_buffers(w);
      w->cs->ws->draws++;
      if (w->cs->ws->no_draw)
         *header = (*header & ~0xff00u) | P3_NOP << 8;
      break;
   case P3_CLEAR_ZMASK: case P3_CLEAR_HIZ: case P3_CLEAR_CMASK:
      fail("packet %#x clears memory on the chip that was not lent", *header >> 8 & 0xff);
   }
}

static void run(struct model_cs *cs, unsigned count)
{
   struct walk w = { .cs = cs, .dw = cs->buf, .count = count };

   w.order = calloc(cs->count + 1, sizeof(w.order[0]));
   if (!w.order)
      fail("no memory");
   while (w.at < count) {
      uint32_t *header = &w.dw[w.at];
      const unsigned n = (*header >> 16 & 0x3fff) + 1;

      if (*header >> 30 == 2) {
         w.at++;
         continue;
      }
      if (*header >> 30 == 1 || w.at + 1 + n > count)
         fail("dword %u, %08x, begins no packet of this stream", w.at, *header);
      w.at += 1 + n;
      if (*header >> 30 == 3) {
         walk_packet3(&w, header, n);
      } else {
         const uint32_t reg = (*header & 0x1fff) << 2;
         const bool one = *header >> 15 & 1;
         for (unsigned i = 0; i < n; i++)
            walk_register(&w, one ? reg : reg + 4 * i, header + 1 + i);
      }
   }
   for (unsigned i = 0; i < cs->count; i++) {
      if (w.order[i] != ORDER_NONE)
         upload(cs->ws, cs->bos[i], w.order[i]);
   }
   card_run(cs->buf, count);
   for (unsigned i = 0; i < cs->count; i++) {
      if (w.order[i] != ORDER_NONE && cs->bos[i]->in_cs_written)
         cs->bos[i]->drawn = true;
   }
   cs->ws->streams++;
   cs->ws->dwords += count;
   free(w.order);
}

static int cs_flush(struct radeon_cmdbuf *rcs, unsigned flags, struct pipe_fence_handle **fence)
{
   struct model_cs *cs = model_cs(rcs);
   unsigned count = rcs->current.cdw;

   if (count > rcs->current.max_dw)
      fail("the driver wrote %u dwords into a stream of %u", count, rcs->current.max_dw);
   if (count) {
      while (count % 8)
         cs->buf[count++] = 0x80000000;
      run(cs, count);
   }
   cs_forget_buffers(cs);
   rcs->current.cdw = 0;
   rcs->used_vram_kb = rcs->used_gart_kb = 0;
   if (fence) {
      struct model_fence *f = CALLOC_STRUCT(model_fence);
      if (f)
         pipe_reference_init(&f->reference, 1);
      cs->ws->base.fence_reference(&cs->ws->base, fence, NULL);
      *fence = (struct pipe_fence_handle *)f;
   }
   return 0;
}

static bool fence_wait(struct radeon_winsys *rws, struct pipe_fence_handle *fence, uint64_t timeout)
{
   return true;
}

static void fence_reference(struct radeon_winsys *rws, struct pipe_fence_handle **to, struct pipe_fence_handle *from)
{
   struct model_fence *old = (struct model_fence *)*to, *new = (struct model_fence *)from;

   if (pipe_reference(old ? &old->reference : NULL, new ? &new->reference : NULL))
      FREE(old);
   *to = from;
}

/* ---- the card as the driver sees it ---- */

static void query_info(struct radeon_winsys *rws, struct radeon_info *info)
{
   memset(info, 0, sizeof(*info));
   info->pci_id = 0x4e44;
   info->r300_num_gb_pipes = 2;                /* Linux, r300_gpu_init: an R300 has two */
   info->r300_num_z_pipes = 1;
   info->gart_page_size = 4096;
   info->vram_size_kb = card_vram_size() / 1024;
   info->vram_vis_size_kb = info->vram_size_kb;
   info->gart_size_kb = 64 * 1024;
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
   return pipe_reference(&model_winsys(rws)->reference, NULL);
}

static void destroy(struct radeon_winsys *rws)
{
   util_vma_heap_finish(&model_winsys(rws)->vram);
   FREE(rws);
}

struct radeon_winsys *r300_model_winsys_create(bool no_draw)
{
   struct model_winsys *ws = CALLOC_STRUCT(model_winsys);

   if (!ws)
      fail("no memory");
   pipe_reference_init(&ws->reference, 1);
   ws->no_draw = no_draw;
   util_vma_heap_init(&ws->vram, VRAM_FIRST, card_vram_size() - VRAM_FIRST);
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

void r300_model_winsys_report(struct radeon_winsys *rws)
{
   const struct model_winsys *ws = model_winsys(rws);

   printf("streams %u, dwords %llu, draws %u%s, bytes written %llu, read %llu\n", ws->streams,
          (unsigned long long)ws->dwords, ws->draws, ws->no_draw ? " (made empty)" : "",
          (unsigned long long)ws->bytes_up, (unsigned long long)ws->bytes_down);
}
