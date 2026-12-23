/*
 * The Radeon 9700 of QEMU (-device ati-radeon-9700), reached over QEMU's qtest protocol: no guest system runs.
 *
 * QEMU is started with "-accel qtest", so its processor never executes; this program writes to the machine's buses in its
 * place.  The machine is mac99: its PCI bridge needs no set-up.
 *   PCI configuration   the bridge's address register at 0xf2800000, its data register at 0xf2c00000
 *   BAR 0               the card's memory at 0x90000000
 *   BAR 2               its registers at 0xa0000000, little-endian
 *   guest memory        ring, page table of the card's GART, indirect buffer and fence, at RAM_*
 * The command processor is set up in the order of Linux's r100_cp_init, r100_pci_gart_enable and r300_ring_start
 * (drivers/gpu/drm/radeon/r100.c, r300.c); a run of commands ends as r300_fence_ring_emit ends one.
 *
 * SPDX-License-Identifier: MIT
 */
#include "card.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CONFIG_ADDRESS 0xf2800000u
#define CONFIG_DATA    0xf2c00000u
#define SLOT           14
#define BAR_VRAM       0x90000000u
#define BAR_REGS       0xa0000000u

/* Guest memory, by its physical address; nothing else uses it. */
#define RAM_START      0x01000000u
#define RAM_RING       (RAM_START + 0x000000u)
#define RAM_FENCE      (RAM_START + 0x010000u)
#define RAM_IB         (RAM_START + 0x020000u)
#define RAM_SIZE       0x00080000u
#define RAM_TABLE      (RAM_START + RAM_SIZE)
/* The same memory as the card addresses it. */
#define GART_START     0x10000000u
#define GART(ram)      ((ram) - RAM_START + GART_START)
#define PAGE           4096u

#define RING_DWORDS    4096u
#define IB_DWORDS      ((RAM_SIZE - 0x020000u) / 4)
#define ANSWER_LIMIT_S 30

/* Registers: Linux, drivers/gpu/drm/radeon/radeon_reg.h and r300_reg.h. */
enum {
   CONFIG_MEMSIZE = 0x00f8,
   AIC_CNTL = 0x01d0, AIC_PT_BASE = 0x01d8, AIC_LO_ADDR = 0x01dc, AIC_HI_ADDR = 0x01e0,
   CP_RB_BASE = 0x0700, CP_RB_CNTL = 0x0704, CP_RB_RPTR_ADDR = 0x070c, CP_RB_WPTR = 0x0714, CP_RB_RPTR_WR = 0x071c,
   CP_IB_BASE = 0x0738, CP_CSQ_CNTL = 0x0740, SCRATCH_UMSK = 0x0770, SCRATCH_ADDR = 0x0774,
   SCRATCH_REG0 = 0x15e0, DST_PIPE_CONFIG = 0x170c, WAIT_UNTIL = 0x1720, ISYNC_CNTL = 0x1724,
   GB_ENABLE = 0x4008, GB_MSPOS0 = 0x4010, GB_MSPOS1 = 0x4014, GB_TILE_CONFIG = 0x4018, GB_SELECT = 0x401c,
   GB_AA_CONFIG = 0x4020, GA_ENHANCE = 0x4274, GA_POLY_MODE = 0x4288, GA_ROUND_MODE = 0x428c,
   RE_SCISSORS_TL = 0x43e0, RE_SCISSORS_BR = 0x43e4, RB3D_DSTCACHE_CTLSTAT = 0x4e4c, ZB_ZCACHE_CTLSTAT = 0x4f18,
};
#define RB_BUF_SWAP_32BIT  (2u << 16)
#define RB_NO_UPDATE       (1u << 27)
#define RB_RPTR_WR_ENA     (1u << 31)
#define CSQ_PRIBM_INDBM    (4u << 28)
#define WAIT_IDLECLEAN     ((1u << 17) | (1u << 16))
#define WAIT_DMA_GUI_IDLE  (1u << 9)
#define PACKET0(reg, n)    ((((n) - 1u) << 16) | ((reg) >> 2))
#define PACKET2            0x80000000u

static pid_t qemu;
static int wire = -1;
static char *answer;                 /* what came over the wire and is not used yet */
static size_t answer_len, answer_room;
static char pid_file[1024], socket_file[1024];
static uint32_t ring_at, fence_seq, vram_bytes;

static void stop_qemu(void)
{
   if (qemu > 0) {
      kill(qemu, SIGKILL);
      waitpid(qemu, NULL, 0);
      qemu = 0;
      unlink(pid_file);
      unlink(socket_file);
   }
}

static void on_signal(int number)
{
   if (qemu > 0)
      kill(qemu, SIGKILL);
   signal(number, SIG_DFL);
   raise(number);
}

static _Noreturn void fail(const char *format, ...)
{
   va_list args;

   fputs("card: ", stderr);
   va_start(args, format);
   vfprintf(stderr, format, args);
   va_end(args);
   fputc('\n', stderr);
   stop_qemu();
   exit(2);
}

static uint32_t swap32(uint32_t v)
{
   return __builtin_bswap32(v);
}

/* ---- the protocol: a line out, a line back ("OK", or "OK <value>") ---- */

static void send_all(const char *data, size_t size)
{
   while (size) {
      ssize_t n = write(wire, data, size);
      if (n < 0 && errno == EINTR)
         continue;
      if (n <= 0)
         fail("QEMU no longer takes commands: %s", strerror(errno));
      data += n;
      size -= n;
   }
}

/* The value of the answer; it stands until the next call. */
static char *receive(void)
{
   static char *line;
   char *end;

   while (!(end = answer_len ? memchr(answer, '\n', answer_len) : NULL)) {
      struct pollfd p = { .fd = wire, .events = POLLIN };
      ssize_t n;

      if (answer_len + 65536 > answer_room) {
         answer_room = 2 * answer_room + 65536;
         answer = realloc(answer, answer_room);
         if (!answer)
            fail("no memory");
      }
      n = poll(&p, 1, ANSWER_LIMIT_S * 1000);
      if (n < 0 && errno == EINTR)
         continue;
      if (n == 0)
         fail("QEMU gave no answer in %d s", ANSWER_LIMIT_S);
      n = read(wire, answer + answer_len, answer_room - answer_len);
      if (n <= 0)
         fail("QEMU has ended");
      answer_len += n;
   }
   free(line);
   line = strndup(answer, end - answer);
   answer_len -= end + 1 - answer;
   memmove(answer, end + 1, answer_len);
   if (!line || strncmp(line, "OK", 2))
      fail("QEMU answered \"%.80s\"", line ? line : "");
   return line[2] ? line + 3 : line + 2;
}

static char *command(const char *format, ...)
{
   char text[128];
   va_list args;
   int n;

   va_start(args, format);
   n = vsnprintf(text, sizeof(text), format, args);
   va_end(args);
   send_all(text, n);
   return receive();
}

/* The processor is big-endian, so writel stores the highest byte first; the buses here are little-endian. */
static void write_le32(uint32_t address, uint32_t value)
{
   command("writel 0x%x 0x%x\n", address, swap32(value));
}

static uint32_t read_le32(uint32_t address)
{
   return swap32((uint32_t)strtoull(command("readl 0x%x\n", address), NULL, 0));
}

static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void write_bytes(uint32_t address, const void *from, size_t size)
{
   const uint8_t *p = from;
   char *text = malloc(size / 3 * 4 + 64), *t = text;

   if (!text)
      fail("no memory");
   t += sprintf(t, "b64write 0x%x 0x%zx ", address, size);
   for (size_t i = 0; i < size; i += 3) {
      size_t left = size - i;
      uint32_t v = p[i] << 16 | (left > 1 ? p[i + 1] << 8 : 0) | (left > 2 ? p[i + 2] : 0);
      *t++ = digits[v >> 18];
      *t++ = digits[v >> 12 & 63];
      *t++ = left > 1 ? digits[v >> 6 & 63] : '=';
      *t++ = left > 2 ? digits[v & 63] : '=';
   }
   *t++ = '\n';
   send_all(text, t - text);
   free(text);
   receive();
}

static void read_bytes(uint32_t address, void *to, size_t size)
{
   const char *text = command("b64read 0x%x 0x%zx\n", address, size);
   uint8_t *p = to;
   size_t n = 0;

   if (strlen(text) != (size + 2) / 3 * 4)
      fail("%zu characters for %zu bytes", strlen(text), size);
   for (; *text; text += 4) {
      uint32_t v = 0;
      for (int k = 0; k < 4; k++) {
         const char *d = text[k] == '=' ? digits : strchr(digits, text[k]);
         if (!d)
            fail("not base64: %.4s", text);
         v = v << 6 | (uint32_t)(d - digits);
      }
      for (int k = 16; k >= 0 && n < size; k -= 8)
         p[n++] = v >> k;
   }
}

/* ---- the card ---- */

uint32_t card_read_reg(uint32_t reg)
{
   return read_le32(BAR_REGS + reg);
}

void card_write_reg(uint32_t reg, uint32_t value)
{
   write_le32(BAR_REGS + reg, value);
}

void card_write_vram(uint32_t offset, const void *from, size_t size)
{
   if (size)
      write_bytes(BAR_VRAM + offset, from, size);
}

void card_read_vram(uint32_t offset, void *to, size_t size)
{
   if (size)
      read_bytes(BAR_VRAM + offset, to, size);
}

uint32_t card_vram_size(void)
{
   return vram_bytes;
}

/* The bridge takes the two low bits of a register's number from the address of the data register. */
static uint32_t config(uint32_t reg)
{
   write_le32(CONFIG_ADDRESS, 1u << SLOT | (reg & ~3u));
   return CONFIG_DATA + (reg & 7);
}

/* Commands go into the ring with the highest byte first: RB_BUF_SWAP_32BIT. */
static void ring_run(const uint32_t *dwords, unsigned count)
{
   uint32_t out[256];
   unsigned n = 0;

   if (count + 16 > sizeof(out) / sizeof(out[0]))
      fail("%u dwords for the ring at once", count);
   if (ring_at + count + 16 > RING_DWORDS) {        /* to the start: the rest is filled with empty packets */
      uint32_t *fill = malloc((RING_DWORDS - ring_at) * 4);
      if (!fill)
         fail("no memory");
      for (unsigned i = 0; i < RING_DWORDS - ring_at; i++)
         fill[i] = swap32(PACKET2);
      write_bytes(RAM_RING + ring_at * 4, fill, (RING_DWORDS - ring_at) * 4);
      free(fill);
      ring_at = 0;
   }
   for (unsigned i = 0; i < count; i++)
      out[n++] = swap32(dwords[i]);
   while ((ring_at + n) % 16)
      out[n++] = swap32(PACKET2);
   write_bytes(RAM_RING + ring_at * 4, out, n * 4);
   ring_at = (ring_at + n) % RING_DWORDS;
   card_write_reg(CP_RB_WPTR, ring_at);
}

/* Ends a run: caches out, everything idle, and the number in the fence, which the card copies to guest memory. */
static void fence(void)
{
   const uint32_t end[] = {
      PACKET0(RE_SCISSORS_TL, 1), 0,
      PACKET0(RE_SCISSORS_BR, 1), 0,
      PACKET0(RB3D_DSTCACHE_CTLSTAT, 1), 2,
      PACKET0(ZB_ZCACHE_CTLSTAT, 1), 1,
      PACKET0(WAIT_UNTIL, 1), WAIT_IDLECLEAN | WAIT_DMA_GUI_IDLE,
      PACKET0(SCRATCH_REG0, 1), ++fence_seq,
   };
   time_t start = time(NULL);

   ring_run(end, sizeof(end) / 4);
   while (read_le32(RAM_FENCE) != fence_seq) {
      if (time(NULL) - start > ANSWER_LIMIT_S)
         fail("fence %u not reached in %d s: the card's copy says %u, its register %u", fence_seq, ANSWER_LIMIT_S,
              read_le32(RAM_FENCE), card_read_reg(SCRATCH_REG0));
   }
}

void card_run(const uint32_t *dwords, unsigned count)
{
   const uint32_t start[] = { PACKET0(CP_IB_BASE, 2), GART(RAM_IB), count };
   uint32_t *swapped;

   if (count > IB_DWORDS)
      fail("%u dwords in one indirect buffer", count);
   swapped = malloc(count * 4);
   if (!swapped)
      fail("no memory");
   for (unsigned i = 0; i < count; i++)
      swapped[i] = swap32(dwords[i]);
   write_bytes(RAM_IB, swapped, count * 4);
   free(swapped);
   ring_run(start, 3);
   fence();
}

static void start_gart(void)
{
   uint8_t table[RAM_SIZE / PAGE * 4];

   for (uint32_t i = 0; i < RAM_SIZE / PAGE; i++) {
      uint32_t page = RAM_START + i * PAGE;
      for (int k = 0; k < 4; k++)
         table[4 * i + k] = page >> 8 * k;
   }
   write_bytes(RAM_TABLE, table, sizeof(table));
   card_write_reg(AIC_CNTL, card_read_reg(AIC_CNTL) | 2);
   card_write_reg(AIC_LO_ADDR, GART_START);
   card_write_reg(AIC_HI_ADDR, GART_START + RAM_SIZE - 1);
   card_write_reg(AIC_PT_BASE, RAM_TABLE);
   card_write_reg(AIC_CNTL, card_read_reg(AIC_CNTL) | 1);
}

static void start_ring(void)
{
   const uint32_t cntl = 11 /* 2 << 11 dwords */ | 9 << 8 | 1 << 18 | RB_BUF_SWAP_32BIT;
   const uint32_t begin[] = {
      PACKET0(ISYNC_CNTL, 1), 0x33,
      PACKET0(GB_TILE_CONFIG, 1), 1 | 3 << 1 | 1 << 4,          /* tiles of 16, two pipes */
      PACKET0(WAIT_UNTIL, 1), WAIT_IDLECLEAN,
      PACKET0(DST_PIPE_CONFIG, 1), 1u << 31,
      PACKET0(GB_SELECT, 1), 0,
      PACKET0(GB_ENABLE, 1), 0,
      PACKET0(RB3D_DSTCACHE_CTLSTAT, 1), 2 | 2 << 2,
      PACKET0(ZB_ZCACHE_CTLSTAT, 1), 1 | 1 << 1,
      PACKET0(WAIT_UNTIL, 1), WAIT_IDLECLEAN,
      PACKET0(GB_AA_CONFIG, 1), 0,
      PACKET0(GB_MSPOS0, 1), 0x66666666,
      PACKET0(GB_MSPOS1, 1), 0x06666666,
      PACKET0(GA_ENHANCE, 1), 3,
      PACKET0(GA_POLY_MODE, 1), 2 << 4 | 2 << 7,
      PACKET0(GA_ROUND_MODE, 1), 1 | 1 << 2,
   };
   const uint8_t none[64] = { 0 };

   write_bytes(RAM_FENCE, none, sizeof(none));
   card_write_reg(CP_RB_CNTL, cntl | RB_NO_UPDATE);
   card_write_reg(CP_RB_BASE, GART(RAM_RING));
   card_write_reg(CP_RB_CNTL, cntl | RB_RPTR_WR_ENA | RB_NO_UPDATE);
   card_write_reg(CP_RB_RPTR_WR, 0);
   card_write_reg(CP_RB_WPTR, 0);
   card_write_reg(CP_RB_RPTR_ADDR, GART(RAM_FENCE) + 32);
   card_write_reg(SCRATCH_ADDR, GART(RAM_FENCE));
   card_write_reg(SCRATCH_UMSK, 0xff);
   card_write_reg(CP_RB_CNTL, cntl);
   card_write_reg(CP_CSQ_CNTL, CSQ_PRIBM_INDBM);
   ring_run(begin, sizeof(begin) / 4);
   fence();
}

void card_open(const char *folder)
{
   const char *install = getenv("R300_QEMU");
   char program[1024], share[1024], qtest[1100], messages[1024], ids[32];
   struct sockaddr_un name = { .sun_family = AF_UNIX };
   struct pollfd p = { .events = POLLIN };
   uint32_t id;
   int server, n;
   FILE *f;

   if (!install)
      fail("$R300_QEMU does not name the QEMU's install folder");
   snprintf(program, sizeof(program), "%s/bin/qemu-system-ppc", install);
   snprintf(share, sizeof(share), "%s/share/qemu", install);
   snprintf(messages, sizeof(messages), "%s/qemu.txt", folder);
   snprintf(pid_file, sizeof(pid_file), "%s/qemu.pid", folder);
   /* A socket's name holds 103 characters: it does not go into the folder, whose path may be longer. */
   snprintf(socket_file, sizeof(socket_file), "%s/r300-model-%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp",
            (int)getpid());
   if (strlen(socket_file) >= sizeof(name.sun_path))
      fail("the path %s is too long for a socket", socket_file);
   strcpy(name.sun_path, socket_file);
   snprintf(qtest, sizeof(qtest), "unix:%s", socket_file);
   server = socket(AF_UNIX, SOCK_STREAM, 0);
   if (server < 0 || bind(server, (struct sockaddr *)&name, sizeof(name)) || listen(server, 1))
      fail("%s: %s", socket_file, strerror(errno));

   signal(SIGPIPE, SIG_IGN);
   signal(SIGINT, on_signal);
   signal(SIGTERM, on_signal);
   signal(SIGABRT, on_signal);
   signal(SIGSEGV, on_signal);
   signal(SIGBUS, on_signal);
   atexit(stop_qemu);

   qemu = fork();
   if (qemu < 0)
      fail("no process: %s", strerror(errno));
   if (qemu == 0) {
      int out = open(messages, O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (out < 0)
         _exit(126);
      dup2(out, 1);
      dup2(out, 2);
      close(server);
      execl(program, program, "-L", share, "-M", "mac99,via=pmu", "-m", "512", "-accel", "qtest", "-qtest", qtest,
            "-qtest-log", "none", "-display", "none", "-vga", "none", "-nic", "none", "-serial", "none", "-monitor", "none",
            "-device", "ati-radeon-9700,addr=e.0,vgamem_mb=128,renderer=metal,romfile=", (char *)NULL);
      _exit(127);
   }
   f = fopen(pid_file, "w");
   if (!f || fprintf(f, "%d\n", (int)qemu) < 0 || fclose(f))
      fail("%s: %s", pid_file, strerror(errno));

   p.fd = server;
   for (int left = ANSWER_LIMIT_S * 10; (n = poll(&p, 1, 100)) <= 0; left--) {
      if (waitpid(qemu, NULL, WNOHANG) == qemu) {
         qemu = 0;
         fail("QEMU ended at its start: %s", messages);
      }
      if (!left)
         fail("QEMU did not call back in %d s", ANSWER_LIMIT_S);
   }
   wire = accept(server, NULL, NULL);
   close(server);
   if (wire < 0)
      fail("no connection: %s", strerror(errno));

   id = read_le32(config(0));
   if (id != 0x4e441002)
      fail("no Radeon 9700 in slot %d: its number reads %08x", SLOT, id);
   write_le32(config(0x10), BAR_VRAM);
   write_le32(config(0x18), BAR_REGS);
   write_le32(config(4), 7);
   vram_bytes = card_read_reg(CONFIG_MEMSIZE);
   if (!vram_bytes || vram_bytes == 0xffffffff)
      fail("the card's registers do not answer");
   snprintf(ids, sizeof(ids), "%04x:%04x", id & 0xffff, id >> 16);
   printf("card %s, %u MiB, over qtest\n", ids, vram_bytes >> 20);
   start_gart();
   start_ring();
}

void card_close(void)
{
   if (wire >= 0)
      close(wire);
   wire = -1;
   stop_qemu();
}
