/* driverrun ROM ANSWERS MICROCODE LOG none|dp: the C code of the driver Firebrand (amdgpu/ and shared/), run as an
 * ordinary program with no card there, from its survey of the ROM to a mode set. A file of registers that remembers what
 * was written stands in for the card, as in atomrun; ANSWERS (answers.tsv) is what a register gives where a program of
 * the ROM waits. MICROCODE is a folder with oland_mc.bin and oland_smc.bin of linux-firmware. With "dp" a DisplayPort
 * monitor is on the card's first output: its line is up, and its AUX channel answers with an EDID and trains the link.
 *
 * LOG has atomrun's lines, with these differences: a register access of the driver itself has "driver" as table and the
 * driver's file and line as offset; an access of a ROM table has the driver's line that called the table as last field;
 * "note step ..." begins a stage of the driver, and "monitor" is what came over AUX.
 * Environment, for other modes and monitors: W, H (1024, 768); DPREV, DPRATE, DPLANES, the first bytes of the DPCD.
 * Exits 0 only when every stage and the mode set ended well. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "amdgpu/frb_display.h"
#include "shared/frb_mode.h"
#undef frb_ps_exec

static const char *names[] = {
#include "names.inc"
};
enum { BAR2 = 0x40000, WINDOW = 256 << 20 };
static FILE *lg;

static int setting(const char *name, int normal)
{
	const char *v = getenv(name);
	return v ? (int)strtol(v, NULL, 0) : normal;
}

/* ---- where the driver is: called from the marks that driverrun.sh sets ---- */

static struct { int table, base, at; } stack[32];
static int depth;
static char place_[80] = "-", caller[80] = "-";

static void mark(char *to, const char *file, int line)
{
	const char *name = strrchr(file, '/');
	snprintf(to, 80, "%s:%d", name ? name + 1 : file, line);
}
void at_line(const char *file, int line) { if (!depth) mark(place_, file, line); }
void at_call(const char *file, int line, int table)
{
	mark(caller, file, line);
	fprintf(lg, "call\t%s\t%s\t-\t-\n", names[table], caller);
}
void table_begins(int table, int base) { depth++; stack[depth].table = table; stack[depth].base = base; }
void table_at(int offset) { stack[depth].at = offset - stack[depth].base; }
void table_ends(void) { depth--; }

static void access_(const char *kind, const char *reg, uint32_t v)
{
	if (depth) fprintf(lg, "%s\t%s\t0x%03X\t%s\t0x%08X\t%s\n", kind, names[stack[depth].table], stack[depth].at, reg, v, caller);
	else fprintf(lg, "%s\tdriver\t%s\t%s\t0x%08X\n", kind, place_, reg, v);
}

/* ---- the card ---- */

static uint32_t regs[BAR2 / 4], pcie[4096], port[256], mc_debug[4096], smc[1 << 18];
static struct { char table[48]; unsigned offset, reg, mask, value; } answers[64];
static int answer_count, failures;

/* the word a register stands for, also behind the pairs of index and data, and its name for the log */
static uint32_t *cell(uint32_t reg, char *name)
{
	static const struct { uint32_t index, data, mask, unit; uint32_t *space; } pairs[] = {
		{ 0x0000, 0x0004, BAR2 - 1, 4, regs },		/* MM_INDEX: any register */
		{ 0x0030, 0x0034, 4095, 1, pcie },		/* PCIE_INDEX */
		{ 0x0038, 0x003C, 255, 1, port },		/* PCIE_PORT_INDEX */
		{ 0x0200, 0x0204, (4 << 18) - 1, 4, smc },	/* SMC_IND_INDEX_0 */
		{ 0x2A44, 0x2A48, 4095, 1, mc_debug },		/* MC_SEQ_IO_DEBUG_INDEX */
	};
	unsigned i;
	for (i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++)
		if (reg == pairs[i].data) {
			sprintf(name, "0x%04X[0x%04X]", reg, regs[pairs[i].index / 4]);
			return pairs[i].space + (regs[pairs[i].index / 4] & pairs[i].mask) / pairs[i].unit;
		}
	sprintf(name, "0x%04X", reg);
	return regs + reg / 4;
}

/* the monitor: AUX channel 2, sense line 1 */
enum { HPD_STATUS = 0x601C, HPD_PAD = 0x65BC, AUX_SW_CONTROL = 0x6254, AUX_SW_STATUS = 0x6260, AUX_SW_DATA = 0x6268 };
static int monitor;
static uint8_t dpcd[0x800], edid[128], sent[32], reply[32];
static int data_at, reply_bytes, edid_at;

static void plug(void)
{
	static const uint8_t head[] = { 0, 255, 255, 255, 255, 255, 255, 0, 0x04, 0x21, 1, 0, 1, 0, 0, 0, 1, 36, 1, 4, 0xA5, 33, 21,
		0x78, 2, 0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54, 0, 8, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 0x64, 0x19, 0, 0x40, 0x41, 0, 0x26, 0x30, 0x18, 0x88, 0x36, 0, 0x4A, 0xD2, 0x10, 0, 0, 0x18 };
	int i, sum = 0;
	memcpy(edid, head, sizeof(head));		/* 1024x768 at 60 Hz is its preferred mode */
	edid[75] = edid[93] = edid[111] = 0x10;		/* three descriptors without content */
	for (i = 0; i < 127; i++) sum += edid[i];
	edid[127] = (uint8_t)-sum;
	dpcd[0] = setting("DPREV", 0x11); dpcd[1] = setting("DPRATE", 0x0A); dpcd[2] = setting("DPLANES", 0x84);
	dpcd[3] = dpcd[6] = 1;
	regs[HPD_STATUS / 4] = 2;
	regs[HPD_PAD / 4] = 1;
}

/* one transaction: 4 bytes of head (request, address, length - 1), then the data to write */
static void aux(void)
{
	int request = sent[0] >> 4, address = (sent[0] & 15) << 16 | sent[1] << 8 | sent[2], n = sent[3] + 1, i;
	if (((regs[AUX_SW_CONTROL / 4] >> 16) & 31) == 3) n = 0;	/* the address alone */
	memset(reply, 0, sizeof(reply));				/* the first byte: ACK */
	reply_bytes = 1;
	fprintf(lg, "monitor\trequest %X\taddress 0x%05X\t%d bytes\t-\n", request, address, n);
	for (i = 0; i < n; i++, address++) {
		if (request == 9) reply[reply_bytes++] = address < 0x800 ? dpcd[address] : 0;
		else if (request == 8 && address < 0x800) {
			dpcd[address] = sent[4 + i];
			if (address != 0x102) continue;			/* TRAINING_PATTERN_SET: trained at the first try */
			if ((sent[4 + i] & 3) == 1) { dpcd[0x202] = dpcd[0x203] = 0x11; dpcd[0x204] = 0; }
			if ((sent[4 + i] & 3) >= 2) { dpcd[0x202] = dpcd[0x203] = 0x77; dpcd[0x204] = 1; }
		} else if (request & 1) reply[reply_bytes++] = edid[edid_at++ & 127];	/* I2C over AUX, address 0x50 */
		else edid_at = sent[4 + i];
	}
}

/* what the card answers by itself; everything else gives what was last written, 0 at the start */
static int card_answers(uint32_t reg, uint32_t *v)
{
	static uint32_t frames;
	int i, n = 0;
	for (i = 0; depth && i < answer_count; i++)
		if (answers[i].reg == reg && answers[i].offset == (unsigned)stack[depth].at &&
		    !strcmp(answers[i].table, names[stack[depth].table])) *v = (*v & ~answers[i].mask) | answers[i].value, n++;
	switch (reg) {		/* the picture runs while bit 0 is set: bit 16 says so, and the vertical blank comes and goes */
	case 0x6E70: *v &= ~0x10000u; if (!(*v & 1)) return n; *v |= 0x10000; return 1;	/* CRTC_CONTROL */
	case 0x6E8C: *v = ++frames & 1; return 1;			/* CRTC_STATUS */
	}
	if (depth && !monitor) return n;
	switch (reg) {
	case AUX_SW_STATUS: *v = 1 | reply_bytes << 24; return 1;
	case AUX_SW_DATA: *v = data_at << 16 | reply[data_at] << 8 | 1; data_at = (data_at + 1) & 31; return 1;
	}
	if (depth) return n;
	switch (reg) {
	case 0x28E8: *v |= 0xC0000000; return 1;	/* MC_SEQ_TRAIN_WAKEUP_CNTL: both halves of the memory are trained */
	case 0x0CA0: case 0x0CC0: *v |= 0x10; return 1;	/* PIPE0/1_DMIF_BUFFER_CONTROL: the buffers are given */
	case 0x6E98: *v = ++frames; return 1;		/* CRTC_STATUS_FRAME_COUNT: the picture runs */
	}
	return 0;
}

static uint32_t mmio_read(void *c, uint32_t reg)
{
	char name[40];
	uint32_t v = *cell(reg, name);
	access_(card_answers(reg, &v) ? "answer" : "read", name, v);
	return v;
}

static void mmio_write(void *c, uint32_t reg, uint32_t v)
{
	char name[40];
	uint32_t *at = cell(reg, name);
	access_("write", name, v);
	*at = v;
	if (reg == AUX_SW_DATA) {
		if (v & 0x80000000) data_at = (v >> 16) & 31;	/* a new place in the buffer */
		if (!(v & 1)) sent[data_at] = v >> 8, data_at = (data_at + 1) & 31;
	}
	if (reg == AUX_SW_CONTROL && (v & 1) && monitor) { aux(); *at &= ~1u; }	/* GO takes itself back */
}

/* ---- what the driver asks of the system ---- */

static uint64_t time_us;
static uint32_t config_read(void *c, uint32_t o) { fprintf(lg, "config\tread\t-\t0x%02X\t-\n", o); return o == 4 ? 2 : 0; }
static void config_write(void *c, uint32_t o, uint32_t v) { fprintf(lg, "config\twrite\t-\t0x%02X\t0x%08X\n", o, v); }
static void delay_us(void *c, uint32_t us) { time_us += us; }
static uint64_t time_ms(void *c) { return (time_us += 5) / 1000; }
static void *get(void *c, size_t size) { return calloc(1, size); }
static void put(void *c, void *p) { free(p); }

static uint8_t *load(const char *path, uint32_t *size)
{
	FILE *f = fopen(path, "rb");
	uint8_t *b = f ? calloc(1, 1 << 18) : NULL;
	if (!b) { fprintf(stderr, "driverrun: cannot read %s\n", path); return NULL; }
	*size = (uint32_t)fread(b, 1, (1 << 18) - 1, f);
	fclose(f);
	return b;
}

static int microcode(void *folder, const char *name, const uint8_t **data, uint32_t *size)
{
	char path[1000];
	snprintf(path, sizeof(path), "%s/%s", (char *)folder, name);
	return (*data = load(path, size)) ? 0 : -2;
}

static void say(void *c, enum frb_log_level level, const char *f, va_list ap)
{
	char b[1200];
	vsnprintf(b, sizeof(b), f, ap);
	fprintf(lg, "note\t%s\n", b);
	if (level == FRB_LOG_ERROR) fprintf(stderr, "driverrun: %s\n", b);
}

/* ---- start: the order of FirebrandCore::start and FirebrandFramebuffer::start ---- */

int main(int argc, char **argv)
{
	static struct frb_os os = { .mmio_read32 = mmio_read, .mmio_write32 = mmio_write, .cfg_read32 = config_read,
		.cfg_write32 = config_write, .delay_us = delay_us, .time_ms = time_ms, .alloc = get, .free = put,
		.firmware = microcode, .log = say };
	static struct frb_device adev;
	struct frb_display *d;
	uint32_t size, screen, i;
	int r = 0, s, output = -1;
	char *l;

	if (argc < 6) { fprintf(stderr, "usage: driverrun ROM ANSWERS MICROCODE LOG none|dp\n"); return 2; }
	os.cookie = argv[3];
	adev.bios = load(argv[1], &adev.bios_size);
	l = (char *)load(argv[2], &size);
	if (!adev.bios || !l || !(lg = fopen(argv[4], "w"))) return 2;
	adev.bios_size = adev.bios[2] * 512;
	for (l = strtok(l, "\n"); l && answer_count < 64; l = strtok(NULL, "\n"))
		answer_count += *l != '#' && sscanf(l, "%47[^\t]\t%x\t%x\t%x\t%x", answers[answer_count].table,
			&answers[answer_count].offset, &answers[answer_count].reg, &answers[answer_count].mask,
			&answers[answer_count].value) == 5;
	regs[0x86D8 / 4] = 0x15000000;			/* CP_ME_CNTL after power on: halted */
	if ((monitor = !strcmp(argv[5], "dp"))) plug();

	adev.os = &os;
	adev.vendor = 0x1002; adev.device = 0x6611; adev.subsys_vendor = 0x103C; adev.subsys_device = 0x3376;
	adev.asic_type = frb_asic_type_of_rev(adev.device, adev.revision);
	adev.row = frb_asic_lookup(adev.device, adev.revision, adev.subsys_vendor, adev.subsys_device);
	if (!adev.row) frb_asic_untested_row(&adev);
	adev.funcs = frb_asic_funcs_of(adev.asic_type);
	adev.num_crtc = adev.funcs->num_crtc;
	adev.audio_pin = -1;
	adev.rmmio_size = BAR2;
	fprintf(lg, "note\tstep survey\n");
	if (frb_atombios_init(&adev)) return 1;
	adev.funcs->early_init(&adev);
	frb_device_survey(&adev);
	adev.stage_done = FRB_STAGE_SURVEY;
	adev.aper = calloc(1, adev.aper_size = WINDOW);
	adev.dummy_page_addr = 0x1000100000ULL;		/* frb_gart_bus_addr_ok takes no address below 0x1000000000 */
	for (s = FRB_STAGE_POST; s <= FRB_STAGE_DCE && !r; s++) {
		fprintf(lg, "note\tstep %s\n", frb_stage_name(s));
		r = frb_device_init(&adev, s);
	}
	d = adev.display;
	for (s = 0; !r && s < d->num_connectors; s++) if (output < 0 && d->conn[s].dpcd[0]) output = s;
	screen = (adev.gmc.stolen_vga_size + 0xFFFFF) & ~0xFFFFFu;
	for (i = 0; output >= 0 && i < (uint32_t)frb_dmt_mode_count; i++) {
		const struct frb_mode *m = &frb_dmt_modes[i];
		if (m->hdisplay != setting("W", 1024) || m->vdisplay != setting("H", 768) || frb_mode_hz(m) != 60) continue;
		fprintf(lg, "note\tstep mode\n");
		r = frb_display_set_mode(&adev, d, &d->conn[output], m, screen, frb_display_align_pitch(m->hdisplay, 32), 32, 0);
		fprintf(lg, "note\tstep cursor\n");
		frb_display_cursor_set(&adev, d, screen + 0x800000, 64, 64);
		frb_display_cursor_move(&adev, d, 10, 10, 1);
		fprintf(lg, "note\tstep off\n");
		frb_display_off(&adev, d);
		break;
	}
	if (monitor && (output < 0 || i == (uint32_t)frb_dmt_mode_count)) r = -1;
	{
		uint64_t sum = 14695981039346656037ULL;
		for (i = 0; i < WINDOW; i++) sum = (sum ^ adev.aper[i]) * 1099511628211ULL;
		fprintf(lg, "note\tthe card's memory, FNV-1a of 256 MB: %016llx\n", (unsigned long long)sum);
	}
	fprintf(lg, r ? "note\tended with %d\n" : "note\tended without error\n", r);
	return fclose(lg) || r ? 1 : 0;
}
