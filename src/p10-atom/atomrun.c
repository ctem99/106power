/* atomrun ROM ANSWERS LOG [TRACE]: runs the programs in the ROM of an AMD Radeon R7 430 (Oland) with no card there.
 * Linux's interpreter (atom.c) and Linux's callers of the ROM's tables (driver.inc, see extract.sh) are the code; a file
 * of registers that remembers what was written stands in for the card, and ANSWERS (answers.tsv) says what a register
 * gives where the program waits for the card. It runs asic_init, then the tables of one mode set, 1024x768 at 60 Hz on
 * the first display controller for the card's VGA output, in the order in which atombios_crtc.c calls them.
 *
 * LOG has a line for each thing the program does, fields between tabs:
 *   call   table  -       -         the parameters as bytes (of asic_init: as Linux gives them, two clocks)
 *   back   table  -       -         the same bytes after the table
 *   read   table  offset  register  value
 *   answer table  offset  register  value     a read answered from ANSWERS
 *   write  table  offset  register  value
 *   delay  table  offset  -         microseconds
 *   note   what the driver around the tables does or says; a driver's own register access has "driver" as table
 * The offset is that of the instruction in the table (its header included), the register the byte address in the card's
 * register space; 0x0004[0x2B88] is the data register 0x0004 while its index register names 0x2B88. The log is the same on every machine. TRACE takes the interpreter's own account of each instruction.
 * Exits 0 only when every table ended by itself, without a complaint of the interpreter, and every answer was used. */
#include "atom.h"
#include "atom-bits.h"
#include "ObjectID.h"
#include "radeon_reg.h"
#include "os.h"

/* ---- text ---- */

static int trace_file = -1, log_file = -1, failures;
static char log_buf[1 << 16], trace_buf[1 << 16];
static size_t log_used, trace_used;

static void put(int f, char *buf, size_t size, size_t *used, const char *s, size_t n)
{
	if (f < 0) return;
	if (*used + n > size) { os_write(f, buf, *used); *used = 0; }
	memcpy(buf + *used, s, n);
	*used += n;
}

static size_t format(char *out, size_t size, const char *f, va_list ap)
{
	size_t n = 0;
#define PUT(c) do { if (n + 1 < size) out[n++] = (c); } while (0)
	for (; *f; f++) {
		char tmp[24], pad = ' ';
		const char *s = tmp;
		int width = 0, len, wide = 0, base = 10, neg = 0;
		unsigned long v = 0;
		if (*f != '%') { PUT(*f); continue; }
		if (*++f == '0') pad = '0', f++;
		while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
		while (*f == 'l' || *f == 'z') wide = 1, f++;
		switch (*f) {
		case '%': PUT('%'); continue;
		case 'c': tmp[0] = va_arg(ap, int); tmp[1] = 0; break;
		case 's': s = va_arg(ap, const char *); break;
		case 'd': case 'i': {
			long d = wide ? va_arg(ap, long) : va_arg(ap, int);
			neg = d < 0; v = neg ? -(unsigned long)d : (unsigned long)d;
			goto number; }
		case 'x': case 'X': base = 16; /* fall through */
		case 'u': v = wide ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
		number: {
			char *p = tmp + sizeof(tmp);
			*--p = 0;
			do *--p = (*f == 'x' ? "0123456789abcdef" : "0123456789ABCDEF")[v % base]; while (v /= base);
			if (neg) *--p = '-';
			s = p;
			break; }
		default: os_error("atomrun: unknown format\n", 24); os_exit(2);
		}
		len = (int)strlen(s);
		for (; width > len; width--) PUT(pad);
		while (*s) PUT(*s++);
	}
#undef PUT
	out[n] = 0;
	return n;
}

static void print(char *out, size_t size, const char *f, ...)
{
	va_list ap;
	va_start(ap, f); format(out, size, f, ap); va_end(ap);
}

static void say(const char *f, ...)
{
	char b[1200];
	va_list ap;
	va_start(ap, f);
	put(log_file, log_buf, sizeof(log_buf), &log_used, b, format(b, sizeof(b), f, ap));
	va_end(ap);
}

static void line(const char *kind, int error, const char *f, va_list ap)
{
	char b[1200];
	size_t n = format(b, sizeof(b) - 1, f, ap);
	while (n && b[n - 1] == '\n') b[--n] = 0;
	say("%s\t%s\n", kind, b);
	if (error) { b[n++] = '\n'; os_error("atomrun: ", 9); os_error(b, n); }
}

void note(const char *f, ...)
{
	va_list ap;
	va_start(ap, f); line("note", 0, f, ap); va_end(ap);
}

static void finish(int code)
{
	os_write(log_file, log_buf, log_used);
	if (trace_file >= 0) os_write(trace_file, trace_buf, trace_used);
	os_exit(code);
}

void complain(const char *f, ...)
{
	va_list ap;
	int name = !strncmp(f, "ATOM BIOS: ", 11);	/* the one message that is no complaint */
	va_start(ap, f); line(name ? "note" : "error", !name, f, ap); va_end(ap);
	failures += !name;
}

/* ---- where the interpreter is: followed from what it prints of itself ---- */

static const char *table_names[] = {
#include "names.inc"
};
enum { TABLES = sizeof(table_names) / sizeof(table_names[0]) };
static struct atom_context *atom;
static struct { int base, offset; } stack[32];
static int depth;
static const char *driver_table = "driver";
static unsigned short here[1 << 16];	/* how often each instruction read a register since the last call */
static int testing, waited;		/* the instruction only tests; how often it did so in a row with one result */

static const char *table_name(int base)
{
	int i;
	for (i = 0; i < TABLES; i++)
		if (get_u16(atom->bios, atom->cmd_table + 4 + 2 * i) == base) return table_names[i];
	return "?";
}

void printk(const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	if (!strncmp(f, ">> execute", 10)) {
		if (++depth == 32) { complain("tables nested too deep"); finish(1); }
		stack[depth].base = va_arg(ap, int);
	} else if (!strcmp(f, "<<\n")) {
		depth--;
	} else if (!strcmp(f, "%s @ 0x%04X\n")) {
		const char *op = va_arg(ap, const char *);
		testing = !strcmp(op, "TEST_REG") || !strcmp(op, "COMPARE_REG");
		stack[depth].offset = va_arg(ap, int) - stack[depth].base;
	} else if (!strcmp(f, "[%d] @ 0x%04X\n")) {
		complain("no instruction %d in %s", va_arg(ap, int), table_name(stack[depth].base));
	}
	va_end(ap);
	if (trace_file >= 0) {
		char b[1200];
		va_start(ap, f);
		put(trace_file, trace_buf, sizeof(trace_buf), &trace_used, b, format(b, sizeof(b), f, ap));
		va_end(ap);
	}
}

static void place(const char *kind)
{
	if (depth) say("%s\t%s\t0x%03X\t", kind, table_name(stack[depth].base), stack[depth].offset);
	else say("%s\t%s\t-\t", kind, driver_table);
}

/* ---- the card ---- */

enum { REGISTERS = 1 << 17 };
static u32 registers[REGISTERS];
u64 card_us;

static struct answer { u32 reg, mask, value; int offset, used; char table[48]; } answers[256];
static int answer_count;

/* Data registers that lead on to what the index register before them names: MM_DATA to any register, PCIE_DATA and
 * MC_SEQ_IO_DEBUG_DATA to registers of the bus and the memory controller that have no address of their own. */
enum { SPACE = 4096 };
static u32 pcie[SPACE], mc_debug[SPACE];

/* the word that REG (counted in words) stands for, and its name for the log */
static u32 *cell(u32 reg, char *name, size_t size)
{
	u32 index, *space = NULL;
	if (reg == 0x0004 / 4) {
		index = registers[0x0000 / 4] & 0x7FFFFFFC;
		if (index / 4 < REGISTERS) space = registers + index / 4;
	} else if (reg == 0x0034 / 4) {
		index = registers[0x0030 / 4];
		if (index < SPACE) space = pcie + index;
	} else if (reg == 0x2A48 / 4) {
		index = registers[0x2A44 / 4];
		if (index < SPACE) space = mc_debug + index;
	} else {
		print(name, size, "0x%04X", reg * 4);
		return registers + reg;
	}
	print(name, size, "0x%04X[0x%04X]", reg * 4, index);
	if (!space) complain("%s: the index is beyond the file", name);
	return space;
}

static int touch(u32 reg)
{
	card_us++;
	if (reg < REGISTERS) return 1;
	complain("register 0x%X is beyond the file", reg * 4);
	return 0;
}

static u32 card_read(struct card_info *c, u32 reg)
{
	u32 v;
	int i, answered = 0;
	char name[32];
	u32 *at;
	if (!touch(reg) || !(at = cell(reg, name, sizeof(name)))) return 0;
	v = *at;
	for (i = 0; depth && i < answer_count; i++) {
		struct answer *a = &answers[i];
		if (a->reg != reg * 4 || a->offset != stack[depth].offset ||
		    strcmp(a->table, table_name(stack[depth].base))) continue;
		v = (v & ~a->mask) | a->value;
		a->used++;
		answered = 1;
	}
	place(answered ? "answer" : "read");
	say("%s\t0x%08X\n", name, v);
	if (depth && testing) {		/* a loop that counts down gives up by itself: that is no answer either */
		static int where;
		static u32 what;
		int pc = stack[depth].base + stack[depth].offset;
		waited = pc == where && v == what ? waited + 1 : 0;
		where = pc; what = v;
		if (waited == 8)
			complain("%s waits at 0x%03X for register 0x%04X, which gives 0x%08X",
				 table_name(stack[depth].base), stack[depth].offset, reg * 4, v);
	}
	if (depth && ++here[stack[depth].base + stack[depth].offset] == 20000) {
		complain("%s reads register 0x%04X at 0x%03X without end",
			 table_name(stack[depth].base), reg * 4, stack[depth].offset);
		finish(1);
	}
	return v;
}

static void card_write(struct card_info *c, u32 reg, u32 v)
{
	char name[32];
	u32 *at;
	if (!touch(reg) || !(at = cell(reg, name, sizeof(name)))) return;
	*at = v;
	place("write");
	say("%s\t0x%08X\n", name, v);
}

/* Linux has no such registers for this card either: its functions for them stop the kernel */
static u32 no_read(struct card_info *c, u32 reg) { complain("MC or PLL register 0x%X read", reg); return 0; }
static void no_write(struct card_info *c, u32 reg, u32 v) { complain("MC or PLL register 0x%X written", reg); }

void card_delay(u32 us)
{
	card_us += us;
	place("delay");
	say("-\t%u\n", us);
}

/* ---- the driver's side of a mode set ---- */

static void bytes(const char *kind, int index, const u8 *p, int n)
{
	say("%s\t%s\t-\t-\t", kind, table_names[index]);
	while (n--) say("%02x", *p++);
	say("\n");
}

/* The callers give the size of the parameters in bytes where the interpreter counts words, so a table may read what lies
 * behind them; here that is always 0. */
static int run_table(struct atom_context *ctx, int index, u32 *params, int size)
{
	static u32 room[256];
	int r;
	memset(room, 0, sizeof(room));
	memcpy(room, params, size);
	memset(here, 0, sizeof(here));
	bytes("call", index, (u8 *)room, size);
	depth = 0;
	r = atom_execute_table(ctx, index, room, 256);
	depth = 0;
	if (r) complain("%s: ended with %d", table_names[index], r);
	bytes("back", index, (u8 *)room, size);
	memcpy(params, room, size);
	return r;
}
#define atom_execute_table run_table
#define RREG32(r) card_read(NULL, (r) / 4)
#define WREG32(r, v) card_write(NULL, (r) / 4, v)
#define AVIVO_D1VGA_CONTROL 0x0330
#define AVIVO_D2VGA_CONTROL 0x0338

static struct drm_connector *radeon_get_connector_for_encoder(struct drm_encoder *);
static int atombios_get_encoder_mode(struct drm_encoder *e) { return ATOM_ENCODER_MODE_CRT; }
static int radeon_encoder_get_dp_bridge_encoder_id(struct drm_encoder *e) { return ENCODER_OBJECT_ID_NONE; }
static bool radeon_dig_monitor_is_duallink(struct drm_encoder *e, u32 clock) { return false; }
static int radeon_get_monitor_bpc(struct drm_connector *c) { return 8; }
static bool radeon_crtc_scaling_mode_fixup(struct drm_crtc *c, const struct drm_display_mode *m,
					   struct drm_display_mode *a) { return true; }
static bool dmi_match(int field, const char *s) { return false; }
#define DMI_PRODUCT_NAME 0
#define radeon_atombios_get_ppll_ss_info(rdev, ss, id) false
#define radeon_atombios_get_igp_ss_overrides(rdev, ss, id) ((void)0)
#define radeon_atombios_get_dentist_vco_freq(rdev) ((void)0)
#define atom_rv515_force_tv_scaler(rdev, crtc) ((void)0)
#define radeon_compute_pll_legacy(...) complain("the legacy computation of the dividers is not here")
#define radeon_legacy_atom_fixup(crtc) ((void)0)
/* what the driver does between the tables with registers of its own accord; not part of the ROM's programs */
#define atombios_crtc_set_base(c, x, y, fb) note("the driver writes the frame buffer's address and format here")
#define radeon_cursor_reset(c) note("the driver writes the cursor's registers here")
#define radeon_crtc_load_lut(c) note("the driver writes the colour table here")
#define radeon_pm_compute_clocks(rdev) ((void)0)
#define drm_crtc_vblank_on(c) ((void)0)
#define drm_crtc_vblank_off(c) ((void)0)

#include "driver.inc"

static struct pci_dev pci = { 0x6611 };
static struct radeon_device card = { .family = CHIP_OLAND, .pdev = &pci, .num_crtc = 2 };	/* radeon_asic.c */
static struct drm_device drm = { &card, 2 };
static struct card_info access = { &drm, card_write, card_read, card_write, card_read, no_write, no_read, no_write, no_read };
static struct radeon_crtc crtcs[2];
static struct radeon_encoder encoder;
static struct radeon_connector connector;

static struct drm_connector *radeon_get_connector_for_encoder(struct drm_encoder *e) { return &connector.base; }

/* the encoder of the ROM's display path for the device (a tag of atombios.h), from the object table */
static int path_encoder(u16 device)
{
	u16 size, start;
	u8 frev, crev;
	int at, n;
	if (!atom_parse_data_header(atom, GetIndexIntoMasterTable(DATA, Object_Header), &size, &frev, &crev, &start))
		return -1;
	at = start + get_u16(atom->bios, start + offsetof(ATOM_OBJECT_HEADER, usDisplayPathTableOffset));
	n = get_u8(atom->bios, at + offsetof(ATOM_DISPLAY_OBJECT_PATH_TABLE, ucNumOfDispPath));
	at += offsetof(ATOM_DISPLAY_OBJECT_PATH_TABLE, asDispPath);
	for (; n--; at += get_u16(atom->bios, at + offsetof(ATOM_DISPLAY_OBJECT_PATH, usSize)))
		if (get_u16(atom->bios, at + offsetof(ATOM_DISPLAY_OBJECT_PATH, usDeviceTag)) == device)
			return get_u16(atom->bios, at + offsetof(ATOM_DISPLAY_OBJECT_PATH, usGraphicObjIds)) & OBJECT_ID_MASK;
	return -1;
}

static bool clocks(void)
{
	struct radeon_device *rdev = &card;
	struct radeon_pll *p1pll = &card.clock.p1pll, *p2pll = &card.clock.p2pll, *dcpll = &card.clock.dcpll;
	if (!radeon_atom_get_clock_info(&drm)) return false;
	if (p1pll->reference_div < 2) p1pll->reference_div = 12;
	if (p2pll->reference_div < 2) p2pll->reference_div = 12;
#include "limits.inc"
	return true;
}

static void mode_set(void)
{
	/* VESA DMT 0x10, as in Linux's drm_edid.c */
	static struct drm_display_mode mode = { 65000, 1024, 1344, 1344, 1048, 1184, 768, 806, 806, 771, 777,
						DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_NVSYNC };
	struct drm_display_mode adjusted = mode;
	struct list_head *l = &drm.mode_config.crtc_list, *e = &drm.mode_config.encoder_list;
	int i, id = path_encoder(ATOM_DEVICE_CRT1_SUPPORT);

	if (id < 0) { complain("the ROM names no VGA output"); return; }
	l->next = l->prev = l;
	for (i = 0; i < 2; i++) {
		struct list_head *h = &crtcs[i].base.head;
		crtcs[i].base.dev = &drm;
		crtcs[i].crtc_id = i;
		crtcs[i].pll_id = ATOM_PPLL_INVALID;
		card.mode_info.crtcs[i] = &crtcs[i];
		h->prev = l->prev; h->next = l; l->prev->next = h; l->prev = h;
	}
	encoder.base = (struct drm_encoder){ &drm, { e, e }, &crtcs[0].base, DRM_MODE_ENCODER_DAC };
	e->next = e->prev = &encoder.base.head;
	encoder.encoder_id = id;
	encoder.devices = encoder.active_device = ATOM_DEVICE_CRT1_SUPPORT;

	/* the order of drm_crtc_helper_set_mode: fixup, prepare, mode_set, commit; the encoder's own tables, which
	 * atombios_encoders.c calls in between, are not run */
	note("mode set: 1024x768 at 60 Hz, display controller 0, VGA, encoder object 0x%02X", id);
	if (!atombios_crtc_mode_fixup(&crtcs[0].base, &mode, &adjusted)) { complain("mode_fixup refused the mode"); return; }
	note("pixel clock's PLL: %d", crtcs[0].pll_id);
	atombios_crtc_prepare(&crtcs[0].base);
	if (atombios_crtc_mode_set(&crtcs[0].base, &mode, &adjusted, 0, 0, NULL)) complain("mode_set failed");
	atombios_crtc_commit(&crtcs[0].base);
}

/* ---- start ---- */

static u32 number(char **p)
{
	u32 v = 0;
	char *s = *p;
	if (s[0] == '0' && s[1] == 'x')
		for (s += 2;; s++) {
			if (*s >= '0' && *s <= '9') v = v << 4 | (*s - '0');
			else if (*s >= 'A' && *s <= 'F') v = v << 4 | (*s - 'A' + 10);
			else break;
		}
	if (*s != '\t' || s == *p) { complain("answers: a number is wrong: line %d", answer_count + 1); finish(2); }
	*p = s + 1;
	return v;
}

/* table, offset, register, mask, value, reason; lines that begin with # are skipped */
static void read_answers(char *p)
{
	while (*p) {
		struct answer *a = &answers[answer_count];
		size_t n = 0;
		if (*p != '#') {
			if (answer_count == 255) { complain("answers: too many"); finish(2); }
			while (*p && *p != '\t' && n + 1 < sizeof(a->table)) a->table[n++] = *p++;
			p++;
			a->offset = number(&p); a->reg = number(&p); a->mask = number(&p); a->value = number(&p);
			answer_count++;
		}
		while (*p && *p != '\n') p++;
		if (*p) p++;
	}
}

int main(int argc, char **argv)
{
	size_t size;
	char *rom, *text;
	int i;

	if (argc < 4) { os_error("usage: atomrun ROM ANSWERS LOG [TRACE]\n", 39); return 2; }
	rom = os_read(argv[1], &size);
	text = os_read(argv[2], &size);
	log_file = os_create(argv[3]);
	if (argc > 4) trace_file = os_create(argv[4]);
	if (!rom || !text || log_file < 0) { os_error("atomrun: cannot open a file\n", 28); return 2; }
	read_answers(text);

	atom_debug = 1;		/* the interpreter's account of itself, which printk above reads */
	atom = atom_parse(&access, rom);
	if (!atom) finish(1);
	card.mode_info.atom_context = atom;

	/* the order of si_init and radeon_modeset_init */
	radeon_atom_initialize_bios_scratch_regs(&drm);
	atom_allocate_fb_scratch(atom);
	if (!clocks()) complain("the ROM has no clock table");
	note("asic_init: engine clock %u, memory clock %u, in 10 kHz", card.clock.default_sclk, card.clock.default_mclk);
	if (atom_asic_init(atom)) complain("asic_init failed");
	depth = 0;
	note("asic_init ended after %u us of delays and accesses", (u32)card_us);
	note("display engine clock: %u, in 10 kHz", card.clock.default_dispclk);
	radeon_atom_disp_eng_pll_init(&card);
	mode_set();
	for (i = 0; i < answer_count; i++)
		if (!answers[i].used) complain("answer %d (%s 0x%03X) was not used", i + 1, answers[i].table, answers[i].offset);
	note(failures ? "ended with errors" : "ended without error");
	finish(failures ? 1 : 0);
	return 0;
}
