/* What Linux's radeon code asks of the kernel, for a program without one: types, byte order, memory, messages, time and
 * the few structures of the display side that the callers of the ROM's tables use, with the fields they use.
 * Included before every Linux file (cc -include). Needs no C library: the PowerPC build has none. */
#ifndef KERNEL_H
#define KERNEL_H
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* the kernel defines __BIG_ENDIAN only on a big-endian processor; C libraries define it always */
#undef __BIG_ENDIAN
#undef __LITTLE_ENDIAN
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define __BIG_ENDIAN 4321
#define le16_to_cpu(x) __builtin_bswap16(x)
#define le32_to_cpu(x) __builtin_bswap32(x)
#else
#define __LITTLE_ENDIAN 1234
#define le16_to_cpu(x) ((uint16_t)(x))
#define le32_to_cpu(x) ((uint32_t)(x))
#endif
#define cpu_to_le16(x) le16_to_cpu(x)
#define cpu_to_le32(x) le32_to_cpu(x)

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);

static inline u32 get_unaligned_le32(const void *p)
{
	const u8 *b = p;
	return b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24;
}
static inline void put_unaligned_le32(u32 v, void *p)
{
	u8 *b = p;
	b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24;
}

/* memory: taken once, never given back */
void *zalloc(size_t);
#define GFP_KERNEL 0
#define kzalloc(n, f) zalloc(n)
#define kcalloc(n, s, f) zalloc((size_t)(n) * (s))
#define kzalloc_obj(t) ((t *)zalloc(sizeof(t)))
#define kfree(p) ((void)(p))
#define ENOMEM 12
#define EINVAL 22

/* messages: printk carries the interpreter's trace, from which atomrun.c follows table and offset */
void printk(const char *, ...);
void complain(const char *, ...);
#define KERN_DEBUG ""
#define pr_info(...) complain(__VA_ARGS__)
#define DRM_ERROR(...) complain(__VA_ARGS__)
#define DRM_INFO(...) note(__VA_ARGS__)
#define DRM_DEBUG(...) note(__VA_ARGS__)
#define DRM_DEBUG_KMS(...) note(__VA_ARGS__)
void note(const char *, ...);
static inline const char *str_yes_no(bool v) { return v ? "yes" : "no"; }

/* time: the card's, not this machine's; it moves with each delay and each register access */
extern u64 card_us;
void card_delay(u32 us);
#define jiffies ((unsigned long)(card_us / 1000))
#define jiffies_to_msecs(j) ((unsigned)(j))
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define udelay(n) card_delay(n)
#define mdelay(n) card_delay((n) * 1000)
#define msleep(n) card_delay((n) * 1000)
#define drm_can_sleep() true

struct mutex { int unused; };
#define mutex_init(m) ((void)(m))
#define mutex_lock(m) ((void)(m))
#define mutex_unlock(m) ((void)(m))

#define unlikely(x) (x)
#define abs(x) __builtin_abs(x)
#define __counted_by(n)
#define __counted_by_le(n)
#define __counted_by_be(n)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define clamp(v, lo, hi) min(max(v, lo), hi)
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_CLOSEST(n, d) (((n) + (d) / 2) / (d))	/* for unsigned numbers */
static inline unsigned long gcd(unsigned long a, unsigned long b)
{
	while (b) { unsigned long t = a % b; a = b; b = t; }
	return a;
}

struct list_head { struct list_head *next, *prev; };
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define list_for_each_entry(pos, head, m) \
	for (pos = container_of((head)->next, __typeof__(*pos), m); &pos->m != (head); \
	     pos = container_of(pos->m.next, __typeof__(*pos), m))

#include "radeon_family.h"
#include "defs.inc"

struct drm_mode_config { struct list_head crtc_list, encoder_list; };
struct drm_device { void *dev_private; int num_crtcs; struct drm_mode_config mode_config; };
struct pci_dev { u16 device; };
struct drm_framebuffer;
struct drm_connector;
struct drm_encoder;

struct drm_display_mode {
	int clock;
	int crtc_hdisplay, crtc_htotal, crtc_hblank_end, crtc_hsync_start, crtc_hsync_end;
	int crtc_vdisplay, crtc_vtotal, crtc_vblank_end, crtc_vsync_start, crtc_vsync_end;
	u32 flags;
};
/* include/uapi/drm/drm_mode.h */
#define DRM_MODE_FLAG_NHSYNC	(1 << 1)
#define DRM_MODE_FLAG_NVSYNC	(1 << 3)
#define DRM_MODE_FLAG_INTERLACE	(1 << 4)
#define DRM_MODE_FLAG_DBLSCAN	(1 << 5)
#define DRM_MODE_FLAG_CSYNC	(1 << 6)
#define DRM_MODE_FLAG_DBLCLK	(1 << 12)
#define DRM_MODE_DPMS_ON	0
#define DRM_MODE_DPMS_STANDBY	1
#define DRM_MODE_DPMS_SUSPEND	2
#define DRM_MODE_DPMS_OFF	3
#define DRM_MODE_ENCODER_DAC	1
#define DRM_MODE_ENCODER_LVDS	3

enum radeon_rmx_type { RMX_OFF, RMX_FULL, RMX_CENTER, RMX_ASPECT };
enum radeon_tv_std { TV_STD_NTSC, TV_STD_PAL, TV_STD_PAL_M, TV_STD_PAL_60, TV_STD_NTSC_J, TV_STD_SCART_PAL,
	TV_STD_SECAM, TV_STD_PAL_CN };

struct drm_crtc { struct drm_device *dev; struct list_head head; struct drm_display_mode mode; };
struct drm_encoder { struct drm_device *dev; struct list_head head; struct drm_crtc *crtc; int encoder_type; };
struct drm_connector { struct drm_encoder *encoder; };

struct radeon_crtc {
	struct drm_crtc base;
	int crtc_id;
	bool enabled;
	enum radeon_rmx_type rmx_type;
	u8 h_border, v_border;
	int output_csc;
	struct drm_display_mode hw_mode;
	struct drm_encoder *encoder;
	struct drm_connector *connector;
	u32 pll_id, pll_flags, pll_reference_div, pll_post_div, adjusted_clock;
	int bpc;
	bool ss_enabled;
	struct radeon_atom_ss ss;
};
struct radeon_encoder {
	struct drm_encoder base;
	u32 encoder_id, devices, active_device;
	int output_csc;
	void *enc_priv;
};
struct radeon_connector { struct drm_connector base; void *con_priv; int pixelclock_for_modeset; };
struct radeon_encoder_atom_dac { enum radeon_tv_std tv_std; };
struct radeon_encoder_atom_dig { bool linkb, coherent_mode; u16 lcd_ss_id; };
struct radeon_connector_atom_dig { int dp_clock; };
#define to_radeon_crtc(x) container_of(x, struct radeon_crtc, base)
#define to_radeon_encoder(x) container_of(x, struct radeon_encoder, base)
#define to_radeon_connector(x) container_of(x, struct radeon_connector, base)

struct atom_context;
struct radeon_device {
	enum radeon_family family;
	unsigned long flags;
	struct pci_dev *pdev;
	int num_crtc;
	struct {
		struct radeon_pll p1pll, p2pll, dcpll, spll, mpll;
		u32 default_mclk, default_sclk, default_dispclk, current_dispclk, dp_extclk, max_pixel_clock, vco_freq;
	} clock;
	struct radeon_mode_info {
		struct atom_context *atom_context;
		struct radeon_crtc *crtcs[2];
		u16 firmware_flags;
	} mode_info;
};
#endif
