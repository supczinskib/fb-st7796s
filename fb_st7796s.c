// SPDX-License-Identifier: GPL-2.0
/*
 * Framebuffer driver for ST7796S LCD panels connected over SPI.
 *
 * Luckfox Pico / RV1103 wiring used by this driver:
 *   SPI0 SCLK -> ST7796S SCL/SCK
 *   SPI0 MOSI -> ST7796S SDA/SDI
 *   GPIO1_C0 -> ST7796S CS
 *   GPIO1_C6 -> ST7796S DC
 *   GPIO1_C7 -> ST7796S RESET
 *   GPIO0_A4 -> ST7796S backlight
 *
 * This is intentionally a small framebuffer driver for simple SPI LCD
 * panels. It provides a Linux fbdev framebuffer and updates the ST7796S
 * display controller from the framebuffer contents.
 */

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/swab.h>
#include <linux/ktime.h>
#include <linux/hrtimer.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/vmalloc.h>
#include <video/mipi_display.h>

#include "fbtft.h"

#define DRVNAME "fb_st7796s"

#define ST7796S_MADCTL_MY  0x80 /* Row Address Order */
#define ST7796S_MADCTL_MX  0x40 /* Column Address Order */
#define ST7796S_MADCTL_MV  0x20 /* Row/Column Exchange */
#define ST7796S_MADCTL_ML  0x10 /* Vertical Refresh Order */
#define ST7796S_MADCTL_BGR 0x08 /* RGB-BGR ORDER */
#define ST7796S_MADCTL_RGB 0x00
#define ST7796S_MADCTL_MH  0x04 /* Horizontal Refresh Order */
#define ST7796S_COLOR      ST7796S_MADCTL_BGR

#define ST7796S_NOP        0x00 /* No Operation */
#define ST7796S_SWRESET    0x01 /* Software reset */
#define ST7796S_RDDID      0x04 /* Read Display ID */
#define ST7796S_RDNUMED    0x05 /* Read Number of the Errors on DSI */
#define ST7796S_RDDST      0x09 /* Read Display Status */
#define ST7796S_RDDPM      0x0A /* Read Display Power Mode */
#define ST7796S_RDDMADCTL  0x0B /* Read Display MADCTL */
#define ST7796S_RDDCOLMOD  0x0C /* Read Display Pixel Format */
#define ST7796S_RDDIM      0x0D /* Read Display Image Mode */
#define ST7796S_RDDSM      0x0E /* Read Display Signal Status */
#define ST7796S_RDDSDR     0x0F /* Read Display Self-Diagnostic Result */
#define ST7796S_SLPIN      0x10 /* Sleep In */
#define ST7796S_SLPOUT     0x11 /* Sleep Out */
#define ST7796S_PTLON      0x12 /* Partial Display Mode On */
#define ST7796S_NORON      0x13 /* Normal Display Mode On */
#define ST7796S_INVOFF     0x20 /* Display Inversion Off */
#define ST7796S_INVON      0x21 /* Display Inversion On */
#define ST7796S_DISPOFF    0x28 /* Display Off */
#define ST7796S_DISPON     0x29 /* Display On */
#define ST7796S_CASET      0x2A /* Column Address Set */
#define ST7796S_RASET      0x2B /* Row Address Set */
#define ST7796S_RAMWR      0x2C /* Memory Write */
#define ST7796S_RAMRD      0x2E /* Memory Read */
#define ST7796S_PTLAR      0x30 /* Partial Area */
#define ST7796S_VSCRDEF    0x33 /* Vertical Scrolling Definition */
#define ST7796S_TEOFF      0x34 /* Tearing Effect Line OFF */
#define ST7796S_TEON       0x35 /* Tearing Effect Line On */
#define ST7796S_MADCTL     0x36 /* Memory Data Access Control */
#define ST7796S_VSCSAD     0x37 /* Vertical Scroll Start Address of RAM */
#define ST7796S_IDMOFF     0x38 /* Idle Mode Off */
#define ST7796S_IDMON      0x39 /* Idle Mode On */
#define ST7796S_COLMOD     0x3A /* Interface Pixel Format */
#define ST7796S_WRMEMC     0x3C /* Write Memory Continue */
#define ST7796S_RDMEMC     0x3E /* Read Memory Continue */
#define ST7796S_STE        0x44 /* Set Tear ScanLine */
#define ST7796S_GSCAN      0x45 /* Get ScanLine */
#define ST7796S_WRDISBV    0x51 /* Write Display Brightness */
#define ST7796S_RDDISBV    0x52 /* Read Display Brightness Value */
#define ST7796S_WRCTRLD    0x53 /* Write CTRL Display */
#define ST7796S_RDCTRLD    0x54 /* Read CTRL value Display */
#define ST7796S_WRCABC     0x55 /* Write Adaptive Brightness Control */
#define ST7796S_RDCABC     0x56 /* Read Content Adaptive Brightness Control */
#define ST7796S_WRCABCMB   0x5E /* Write CABC Minimum Brightness */
#define ST7796S_RDCABCMB   0x5F /* Read CABC Minimum Brightness */
#define ST7796S_RDFCS      0xAA /* Read First Checksum */
#define ST7796S_RDCFCS     0xAF /* Read Continue Checksum */
#define ST7796S_RDID1      0xDA /* Read ID1 */
#define ST7796S_RDID2      0xDB /* Read ID2 */
#define ST7796S_RDID3      0xDC /* Read ID3 */

#define ST7796S_IFMODE     0xB0 /* Interface Mode Control */
#define ST7796S_FRMCTR1    0xB1 /* Frame Rate Control (In Normal Mode/Full Colors) */
#define ST7796S_FRMCTR2    0xB2 /* Frame Rate Control 2 (In Idle Mode/8 colors) */
#define ST7796S_FRMCTR3    0xB3 /* Frame Rate Control 3(In Partial Mode/Full Colors) */
#define ST7796S_DIC        0xB4 /* Display Inversion Control */
#define ST7796S_BPC        0xB5 /* Blanking Porch Control */
#define ST7796S_DFC        0xB6 /* Display Function Control */
#define ST7796S_EM         0xB7 /* Entry Mode Set */
#define ST7796S_PWR1       0xC0 /* Power Control 1 */
#define ST7796S_PWR2       0xC1 /* Power Control 2 */
#define ST7796S_PWR3       0xC2 /* Power Control 3 */
#define ST7796S_VCMPCTL    0xC5 /* VCOM Control */
#define ST7796S_VCMOST     0xC6 /* VCOM Offset Register */
#define ST7796S_NVMADW     0xD0 /* NVM Address/Data Write */
#define ST7796S_NVMBPROG   0xD1 /* NVM Byte Program */
#define ST7796S_NVMSTRD    0xD2 /* NVM Status Read */
#define ST7796S_RDID4      0xD3 /* Read ID4 */
#define ST7796S_PGC        0xE0 /* Positive Gamma Control */
#define ST7796S_NGC        0xE1 /* Negative Gamma Control */
#define ST7796S_DGC1       0xE2 /* Digital Gamma Control 1 */
#define ST7796S_DGC2       0xE3 /* Digital Gamma Control 2 */
#define ST7796S_DOCA       0xE8 /* Display Output Ctrl Adjust */
#define ST7796S_CSCON      0xF0 /* Command Set Control */
#define ST7796S_SPIRC      0xFB /* SPI Read Control */

#define TFT_NO_ROTATION           (ST7796S_MADCTL_MV)
#define TFT_ROTATE_90             (ST7796S_MADCTL_MX)
#define TFT_ROTATE_180            (ST7796S_MADCTL_MV | ST7796S_MADCTL_MX | ST7796S_MADCTL_MY)
#define TFT_ROTATE_270            (ST7796S_MADCTL_MY)

#define ST7796S_MAX_PENDING_RANGES 16

/*
 * Threshold in pixels for splitting dirty regions when using the SPLIT
 * update method.  If two changed areas are separated by at least this
 * many pixels along either axis, they will be uploaded as separate
 * rectangles.  Only axis-aligned distances are considered; no
 * diagonal/Euclidean distance calculation is performed in order to
 * minimise analysis cost.
 */
#define ST7796S_SPLIT_THRESHOLD 64

/* Maximum number of clusters that the split method will track.
 * Theoretically the number of clusters could be as high as
 * (xres / ST7796S_SPLIT_THRESHOLD) * (yres / ST7796S_SPLIT_THRESHOLD),
 * which for a 320x480 display with a threshold of 64 is 35.  A
 * modest upper bound of 64 clusters is sufficient for this use‑case.
 */
#define ST7796S_MAX_CLUSTERS 64

/*
 * A cluster describes a rectangular region of changed pixels discovered
 * by the split update algorithm.  Each cluster maintains its own
 * minimum/maximum bounds across both axes.  We define this struct
 * globally so that it can be referenced from both the update logic
 * and the persistent optimisation state.  Declaring it here avoids
 * duplicating the definition inside st7796s_flush_region and enables
 * reuse of a preallocated array of clusters between flushes.
 */
struct st7796s_split_cluster {
    unsigned int x_min;
    unsigned int x_max;
    unsigned int y_min;
    unsigned int y_max;
};

struct st7796s_optim_state {
	u8 *shadow;
	size_t shadow_len;
	u8 *present;
	size_t present_len;
	u8 *bbox_txbuf;
	size_t bbox_txbuf_len;
	struct spi_transfer *bbox_xfers;
	unsigned int bbox_xfers_cap;
	bool bbox_try_16bpw;
	bool shadow_valid;

    /*
     * Persistent buffer for the split update method.  The split
     * algorithm groups changed regions into clusters separated by
     * ST7796S_SPLIT_THRESHOLD pixels.  Rather than allocating a new
     * array on every flush, we maintain a preallocated array here.
     * If memory allocation fails during initialisation, this pointer
     * remains NULL and the split method will fall back to a simple
     * bounding‑box update.  The array holds ST7796S_MAX_CLUSTERS
     * cluster structures.
     */
    struct st7796s_split_cluster *split_clusters;

	struct fbtft_par *par;
	struct work_struct frame_work;
	struct hrtimer frame_timer;
	struct mutex flush_lock;
	spinlock_t pending_lock;
	bool timer_active;
	bool work_queued;
	bool work_running;
	unsigned int pending_count;
	unsigned int pending_start[ST7796S_MAX_PENDING_RANGES];
	unsigned int pending_end[ST7796S_MAX_PENDING_RANGES];
	u64 last_flush_ns;
};

static int st7796s_bl_gpio = -1;
static int st7796s_bl_active_high = 1;
static int st7796s_rst_gpio = -1;
static int st7796s_rst_active_high = 1;

enum st7796s_debug_mode {
	ST7796S_DEBUG_NONE = 0,
	ST7796S_DEBUG_STATUS = 1,
	ST7796S_DEBUG_BORDER = 2,
	ST7796S_DEBUG_STATUS_AND_BORDER = 3,
};

enum st7796s_update_method {
    ST7796S_UPDATE_DEFAULT = 0,
    ST7796S_UPDATE_BOUNDING_BOX = 1,
    /*
     * The split update method performs a minimal-cost grouping of changed
     * regions.  When changes on the framebuffer are separated by at least
     * ST7796S_SPLIT_THRESHOLD pixels horizontally or vertically, they are
     * handled as separate rectangles rather than one large bounding box.
     * This reduces tearing artefacts by avoiding unnecessarily large
     * unified updates.
     */
    ST7796S_UPDATE_SPLIT = 2,
};

static int st7796s_debug = ST7796S_DEBUG_NONE;
module_param_named(debug, st7796s_debug, int, 0644);
MODULE_PARM_DESC(debug, "Debug mode: 0=off, 1=status only, 2=border only, 3=status and border");

static unsigned int st7796s_update_method = ST7796S_UPDATE_SPLIT;
module_param_named(update_method, st7796s_update_method, uint, 0644);
MODULE_PARM_DESC(update_method,
                "Update method: 0=default, 1=bounding-box, 2=split (default)");

static unsigned int st7796s_fps_max = 60;
module_param_named(fps_max, st7796s_fps_max, uint, 0644);
MODULE_PARM_DESC(fps_max, "Maximum LCD update rate in frames per second (0 = unlimited)");

static unsigned int st7796s_bbox_chunk_bytes = 16384;
module_param_named(bbox_chunk_bytes, st7796s_bbox_chunk_bytes, uint, 0644);
MODULE_PARM_DESC(bbox_chunk_bytes, "Maximum bytes per SPI transfer inside one BBOX message (default 16384)");

static bool st7796s_debug_stats_enabled(void)
{
	return st7796s_debug == ST7796S_DEBUG_STATUS ||
	       st7796s_debug == ST7796S_DEBUG_STATUS_AND_BORDER;
}

static bool st7796s_debug_border_enabled(void)
{
	return st7796s_debug == ST7796S_DEBUG_BORDER ||
	       st7796s_debug == ST7796S_DEBUG_STATUS_AND_BORDER;
}

static unsigned long st7796s_debug_last_update_us;

static unsigned long st7796s_debug_last_analyze_us;

static unsigned long st7796s_debug_last_lcd_us;

static unsigned long st7796s_debug_last_bytes;

static unsigned int st7796s_debug_last_width;

static unsigned int st7796s_debug_last_height;

static int st7796s_debug_last_mode;

static unsigned int st7796s_debug_last_rects;

static unsigned long st7796s_debug_last_area;

static unsigned int st7796s_debug_last_msgs;

#define ST7796S_AVGUPD_WINDOW_NS (60ULL * NSEC_PER_SEC)
#define ST7796S_AVGUPD_MAX_SAMPLES 4096U

struct st7796s_avgupd_sample {
	u64 ts_ns;
	u32 upd_us;
};

static DEFINE_SPINLOCK(st7796s_avgupd_lock);
static struct st7796s_avgupd_sample st7796s_avgupd_samples[ST7796S_AVGUPD_MAX_SAMPLES];
static u32 st7796s_avgupd_head;
static u32 st7796s_avgupd_tail;
static u32 st7796s_avgupd_count;
static u64 st7796s_avgupd_sum_us;
static unsigned long st7796s_debug_avg_update_us;

#define ST7796S_DEBUG_FPS_WINDOW_NS NSEC_PER_SEC
#define ST7796S_DEBUG_FPS_MAX_SAMPLES 4096U

struct st7796s_debug_fps_sample {
	u64 ts_ns;
};

static DEFINE_SPINLOCK(st7796s_debug_fps_lock);
static struct st7796s_debug_fps_sample st7796s_debug_fps_samples[ST7796S_DEBUG_FPS_MAX_SAMPLES];
static u32 st7796s_debug_fps_head;
static u32 st7796s_debug_fps_tail;
static u32 st7796s_debug_fps_count;
static unsigned int st7796s_debug_fps;

static void st7796s_avgupd_refresh_locked(u64 now_ns)
{
	while (st7796s_avgupd_count) {
		struct st7796s_avgupd_sample *s = &st7796s_avgupd_samples[st7796s_avgupd_tail];

		if (now_ns - s->ts_ns <= ST7796S_AVGUPD_WINDOW_NS)
			break;

		st7796s_avgupd_sum_us -= s->upd_us;
		st7796s_avgupd_tail = (st7796s_avgupd_tail + 1U) % ST7796S_AVGUPD_MAX_SAMPLES;
		st7796s_avgupd_count--;
	}

	st7796s_debug_avg_update_us = st7796s_avgupd_count ?
		(unsigned long)div_u64(st7796s_avgupd_sum_us, st7796s_avgupd_count) : 0UL;
}

static void st7796s_avgupd_push(unsigned long update_us)
{
	unsigned long flags;
	u64 now_ns = ktime_get_ns();
	u32 stored = (u32)min(update_us, (unsigned long)U32_MAX);

	spin_lock_irqsave(&st7796s_avgupd_lock, flags);

	st7796s_avgupd_refresh_locked(now_ns);

	if (st7796s_avgupd_count == ST7796S_AVGUPD_MAX_SAMPLES) {
		struct st7796s_avgupd_sample *s = &st7796s_avgupd_samples[st7796s_avgupd_tail];
		st7796s_avgupd_sum_us -= s->upd_us;
		st7796s_avgupd_tail = (st7796s_avgupd_tail + 1U) % ST7796S_AVGUPD_MAX_SAMPLES;
		st7796s_avgupd_count--;
	}

	st7796s_avgupd_samples[st7796s_avgupd_head].ts_ns = now_ns;
	st7796s_avgupd_samples[st7796s_avgupd_head].upd_us = stored;
	st7796s_avgupd_head = (st7796s_avgupd_head + 1U) % ST7796S_AVGUPD_MAX_SAMPLES;
	st7796s_avgupd_sum_us += stored;
	st7796s_avgupd_count++;

	st7796s_avgupd_refresh_locked(now_ns);

	spin_unlock_irqrestore(&st7796s_avgupd_lock, flags);
}

static unsigned long st7796s_avgupd_get(void)
{
	unsigned long flags;
	unsigned long avg_us;

	spin_lock_irqsave(&st7796s_avgupd_lock, flags);
	st7796s_avgupd_refresh_locked(ktime_get_ns());
	avg_us = st7796s_debug_avg_update_us;
	spin_unlock_irqrestore(&st7796s_avgupd_lock, flags);

	return avg_us;
}

static void st7796s_debug_fps_refresh_locked(u64 now_ns)
{
	while (st7796s_debug_fps_count) {
		struct st7796s_debug_fps_sample *s = &st7796s_debug_fps_samples[st7796s_debug_fps_tail];

		if (now_ns - s->ts_ns <= ST7796S_DEBUG_FPS_WINDOW_NS)
			break;

		st7796s_debug_fps_tail = (st7796s_debug_fps_tail + 1U) % ST7796S_DEBUG_FPS_MAX_SAMPLES;
		st7796s_debug_fps_count--;
	}

	st7796s_debug_fps = st7796s_debug_fps_count;
}

static void st7796s_debug_fps_push_event(void)
{
	unsigned long flags;
	u64 now_ns = ktime_get_ns();

	spin_lock_irqsave(&st7796s_debug_fps_lock, flags);

	st7796s_debug_fps_refresh_locked(now_ns);

	if (st7796s_debug_fps_count == ST7796S_DEBUG_FPS_MAX_SAMPLES) {
		st7796s_debug_fps_tail = (st7796s_debug_fps_tail + 1U) % ST7796S_DEBUG_FPS_MAX_SAMPLES;
		st7796s_debug_fps_count--;
	}

	st7796s_debug_fps_samples[st7796s_debug_fps_head].ts_ns = now_ns;
	st7796s_debug_fps_head = (st7796s_debug_fps_head + 1U) % ST7796S_DEBUG_FPS_MAX_SAMPLES;
	st7796s_debug_fps_count++;

	st7796s_debug_fps_refresh_locked(now_ns);

	spin_unlock_irqrestore(&st7796s_debug_fps_lock, flags);
}

static unsigned int st7796s_debug_fps_get(void)
{
	unsigned long flags;
	unsigned int fps;

	spin_lock_irqsave(&st7796s_debug_fps_lock, flags);
	st7796s_debug_fps_refresh_locked(ktime_get_ns());
	fps = st7796s_debug_fps;
	spin_unlock_irqrestore(&st7796s_debug_fps_lock, flags);

	return fps;
}

static const char *st7796s_method_name(unsigned int method)
{
    switch (method) {
    case ST7796S_UPDATE_DEFAULT:
            return "DEFAULT";
    case ST7796S_UPDATE_BOUNDING_BOX:
            return "BBOX";
    case ST7796S_UPDATE_SPLIT:
            return "SPLIT";
    default:
            return "UNKNOWN";
    }
}

static const char *st7796s_update_mode_name(int mode)
{
	switch (mode) {
	case 0: return "NONE";
	case 1: return "PARTIAL";
	case 2: return "FULL";
	default: return "UNKNOWN";
	}
}

static int st7796s_append_ms(char *buf, size_t size, const char *name, unsigned long us)
{
	return scnprintf(buf, size, "%s=%lu.%03lums", name, us / 1000UL, us % 1000UL);
}

static int st7796s_param_get_debug_status(char *buffer, const struct kernel_param *kp)
{
	int len = 0;

    len += scnprintf(buffer + len, PAGE_SIZE - len, "method=%s mode=%s fps=%u ",
        st7796s_method_name(min_t(unsigned int, st7796s_update_method, ST7796S_UPDATE_SPLIT)),
        st7796s_update_mode_name(st7796s_debug_last_mode),
        st7796s_debug_fps_get());
	len += st7796s_append_ms(buffer + len, PAGE_SIZE - len, "avgupd", st7796s_avgupd_get());
	len += scnprintf(buffer + len, PAGE_SIZE - len, " ");
	len += st7796s_append_ms(buffer + len, PAGE_SIZE - len, "update", st7796s_debug_last_update_us);
	len += scnprintf(buffer + len, PAGE_SIZE - len, " ");
	len += st7796s_append_ms(buffer + len, PAGE_SIZE - len, "analyze", st7796s_debug_last_analyze_us);
	len += scnprintf(buffer + len, PAGE_SIZE - len, " ");
	len += st7796s_append_ms(buffer + len, PAGE_SIZE - len, "lcd", st7796s_debug_last_lcd_us);
	len += scnprintf(buffer + len, PAGE_SIZE - len, " bytes=%luB msgs=%u ",
		st7796s_debug_last_bytes, st7796s_debug_last_msgs);

	len += scnprintf(buffer + len, PAGE_SIZE - len, "rect=%ux%upx\n",
		st7796s_debug_last_width, st7796s_debug_last_height);

	return len;
}

static const struct kernel_param_ops st7796s_debug_status_param_ops = {
	.get = st7796s_param_get_debug_status,
};

module_param_cb(debug_status, &st7796s_debug_status_param_ops, NULL, 0444);


static void st7796s_set_bl(int on)
{
	if (gpio_is_valid(st7796s_bl_gpio)) {
		int val = on ? (st7796s_bl_active_high ? 1 : 0) : (st7796s_bl_active_high ? 0 : 1);
		gpio_set_value(st7796s_bl_gpio, val);
	}
}

static struct st7796s_optim_state *st7796s_get_state(struct fbtft_par *par)
{
	return par ? par->extra : NULL;
}

static bool st7796s_scan_line_diff(const u8 *new_row, const u8 *old_row,
			       unsigned int xres,
			       unsigned int *left,
			       unsigned int *right);

static void st7796s_flush_region(struct fbtft_par *par,
			     const u8 *vmem,
			     unsigned int start_line,
			     unsigned int end_line);
static void st7796s_schedule_present_locked(struct st7796s_optim_state *state);
static enum hrtimer_restart st7796s_frame_timer_cb(struct hrtimer *timer);

static void st7796s_add_pending_range_locked(struct st7796s_optim_state *state,
                                     unsigned int start_line, unsigned int end_line)
{
    unsigned int yres;

    if (!state || !state->par || !state->par->info)
        return;

    /*
     * The fbtft core always marks the entire framebuffer as dirty, so any
     * requested range from the upper layers covers the full height of the
     * display. Collecting and merging multiple ranges therefore provides
     * no benefit. Instead of building a list of pending ranges, we
     * unconditionally mark the whole display as needing an update.  This
     * simplifies scheduling logic while still respecting the configured
     * fps limit and allows st7796s_flush_region() to perform its own
     * diff analysis to limit the amount of data sent to the LCD.
     */
    yres = state->par->info->var.yres;
    if (!yres)
        return;

    state->pending_start[0] = 0;
    state->pending_end[0] = yres - 1;
    state->pending_count = 1;
}
static void st7796s_frame_work_fn(struct work_struct *work);

static bool st7796s_snapshot_ranges(struct st7796s_optim_state *state,
				 struct fb_info *info,
				 const unsigned int *start_lines,
				 const unsigned int *end_lines,
				 unsigned int count)
{
	const u8 *src;
	u8 *dst;
	unsigned int stride;
	unsigned int yres;
	unsigned int i;
	unsigned int snap_start[ST7796S_MAX_PENDING_RANGES];
	unsigned int snap_end[ST7796S_MAX_PENDING_RANGES];
	unsigned int snap_count = 0;
	bool any_diff = false;

	if (!state || !state->present || !info || !info->screen_base || !count)
		return false;

	src = (const u8 *)info->screen_base;
	dst = state->present;
	stride = info->fix.line_length;
	yres = info->var.yres;

	for (i = 0; i < count; i++) {
		unsigned int copy_start = start_lines[i];
		unsigned int copy_end = end_lines[i];
		unsigned int j;
		bool inserted = false;

		if (copy_start > copy_end || copy_start >= yres)
			continue;
		if (copy_end >= yres)
			copy_end = yres - 1;

		for (j = 0; j < snap_count; j++) {
			if (copy_end + 1 < snap_start[j] || copy_start > snap_end[j] + 1)
				continue;

			if (copy_start < snap_start[j])
				snap_start[j] = copy_start;
			if (copy_end > snap_end[j])
				snap_end[j] = copy_end;

			while (j + 1 < snap_count && snap_end[j] + 1 >= snap_start[j + 1]) {
				if (snap_end[j + 1] > snap_end[j])
					snap_end[j] = snap_end[j + 1];
				memmove(&snap_start[j + 1], &snap_start[j + 2],
					(snap_count - j - 2) * sizeof(snap_start[0]));
				memmove(&snap_end[j + 1], &snap_end[j + 2],
					(snap_count - j - 2) * sizeof(snap_end[0]));
				snap_count--;
			}

			inserted = true;
			break;
		}

		if (inserted)
			continue;

		if (snap_count < ST7796S_MAX_PENDING_RANGES) {
			j = snap_count++;
			while (j > 0 && copy_start < snap_start[j - 1]) {
				snap_start[j] = snap_start[j - 1];
				snap_end[j] = snap_end[j - 1];
				j--;
			}
			snap_start[j] = copy_start;
			snap_end[j] = copy_end;
		} else {
			snap_start[0] = min(snap_start[0], copy_start);
			snap_end[0] = max(snap_end[snap_count - 1], copy_end);
			snap_count = 1;
		}
	}

	for (i = 0; i < snap_count; i++) {
		size_t offset = (size_t)snap_start[i] * stride;
		size_t bytes = (size_t)(snap_end[i] - snap_start[i] + 1) * stride;
		unsigned int words = bytes / sizeof(u64);
		unsigned int tries;
		bool range_diff = false;
		u64 *dst64 = (u64 *)(dst + offset);
		const u64 *src64 = (const u64 *)(src + offset);
		unsigned int w;

		for (w = 0; w < words; w++) {
			u64 val = src64[w];

			if (val == dst64[w])
				continue;

			range_diff = true;
			dst64[w] = val;
			w++;
			if (w < words)
				memcpy(&dst64[w], &src64[w], (size_t)(words - w) * sizeof(u64));
			break;
		}

		if (!range_diff)
			continue;

		any_diff = true;

		for (tries = 0; tries < 3; tries++) {
			bool match = true;

			for (w = 0; w < words; w++) {
				u64 val = src64[w];

				if (val == dst64[w])
					continue;

				match = false;
				dst64[w] = val;
				w++;
				if (w < words)
					memcpy(&dst64[w], &src64[w], (size_t)(words - w) * sizeof(u64));
				break;
			}

			if (match)
				break;
		}
	}

	return any_diff;
}

static inline void st7796s_copy_rect_to_shadow(const u8 *vmem, u8 *shadow,
					     unsigned int stride,
					     unsigned int x_start,
					     unsigned int y_start,
					     unsigned int width,
					     unsigned int height)
{
	size_t row_bytes = (size_t)width << 1;
	size_t offset = (size_t)y_start * stride + ((size_t)x_start << 1);

	if (x_start == 0 && row_bytes == stride) {
		memcpy(shadow + offset, vmem + offset, (size_t)height * stride);
		return;
	}

	while (height--) {
		memcpy(shadow + offset, vmem + offset, row_bytes);
		offset += stride;
	}
}

static inline bool st7796s_row_changed_words(const u32 *new32, const u32 *old32,
					    unsigned int words)
{
	switch (words) {
	case 4:
		return new32[0] != old32[0] || new32[1] != old32[1] ||
		       new32[2] != old32[2] || new32[3] != old32[3];
	case 8:
		return new32[0] != old32[0] || new32[1] != old32[1] ||
		       new32[2] != old32[2] || new32[3] != old32[3] ||
		       new32[4] != old32[4] || new32[5] != old32[5] ||
		       new32[6] != old32[6] || new32[7] != old32[7];
	default:
		while (words--) {
			if (*new32++ != *old32++)
				return true;
		}
		return false;
	}
}

static int st7796s_alloc_shadow(struct fbtft_par *par)
{
	struct st7796s_optim_state *state;
	size_t len;

	if (!par || !par->info)
		return -EINVAL;

	state = st7796s_get_state(par);
	if (!state) {
        state = kzalloc(sizeof(*state), GFP_KERNEL);
		if (!state)
			return -ENOMEM;
		par->extra = state;
		state->par = par;
		state->bbox_try_16bpw = true;
	mutex_init(&state->flush_lock);
		spin_lock_init(&state->pending_lock);
		INIT_WORK(&state->frame_work, st7796s_frame_work_fn);
		hrtimer_init(&state->frame_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
		state->frame_timer.function = st7796s_frame_timer_cb;

        /*
         * Allocate the persistent cluster buffer for the split method.
         * We zero‑initialise the array so that any unused entries have
         * predictable values.  If allocation fails we simply leave the
         * pointer NULL; the split update path will detect this and
         * fall back to the bounding‑box algorithm.
         */
        state->split_clusters = kcalloc(ST7796S_MAX_CLUSTERS,
                                        sizeof(struct st7796s_split_cluster),
                                        GFP_KERNEL);
	} else {
		state->par = par;
	}

	len = par->info->fix.smem_len;
	if (!len)
		return -EINVAL;

	if (!state->shadow) {
		state->shadow = vzalloc(len);
		if (!state->shadow)
			return -ENOMEM;
		state->shadow_len = len;
		state->shadow_valid = false;
	} else if (state->shadow_len < len) {
		vfree(state->shadow);
		state->shadow = vzalloc(len);
		if (!state->shadow) {
			state->shadow_len = 0;
			return -ENOMEM;
		}
		state->shadow_len = len;
		state->shadow_valid = false;
	}

	if (!state->present) {
		state->present = vzalloc(len);
		if (!state->present)
			return -ENOMEM;
		state->present_len = len;
	} else if (state->present_len < len) {
		vfree(state->present);
		state->present = vzalloc(len);
		if (!state->present) {
			state->present_len = 0;
			return -ENOMEM;
		}
		state->present_len = len;
	}


	return 0;
}

static void st7796s_free_shadow(struct fbtft_par *par)
{
	struct st7796s_optim_state *state = st7796s_get_state(par);

	if (!state)
		return;

	hrtimer_cancel(&state->frame_timer);
	cancel_work_sync(&state->frame_work);

	vfree(state->shadow);
	state->shadow = NULL;
	state->shadow_len = 0;
	vfree(state->present);
	state->present = NULL;
	state->present_len = 0;
	vfree(state->bbox_txbuf);
	state->bbox_txbuf = NULL;
	state->bbox_txbuf_len = 0;
	kfree(state->bbox_xfers);
	state->bbox_xfers = NULL;
	state->bbox_xfers_cap = 0;
	state->shadow_valid = false;

    /* Free the persistent split cluster buffer if it was allocated */
    kfree(state->split_clusters);
    state->split_clusters = NULL;

	kfree(state);
	par->extra = NULL;
}

/*
 * st7796s_scan_line_diff() – Determine the horizontal span of pixels that differ
 * between two framebuffer rows.
 *
 * This helper returns true and sets @left and @right to the lowest and
 * highest x‑coordinates of differing pixels in a row, or false if the
 * rows are identical.  To reduce the number of comparisons, it operates
 * on 64‑bit words (each containing four pixels).  Any difference within
 * a 64‑bit word marks the entire quad of pixels as changed, which may
 * slightly enlarge the dirty region but greatly accelerates scanning on
 * 32‑ and 64‑bit CPUs.  Residual pixels at the end of the row are
 * handled separately.
 */
static bool st7796s_scan_line_diff(const u8 *new_row, const u8 *old_row,
                               unsigned int xres,
                               unsigned int *left,
                               unsigned int *right)
{
    const u64 *new64 = (const u64 *)new_row;
    const u64 *old64 = (const u64 *)old_row;
    unsigned int quad_words = xres >> 2;
    unsigned int first_quad = 0;
    unsigned int last_quad;

    while (first_quad < quad_words && new64[first_quad] == old64[first_quad])
        first_quad++;

    if (first_quad == quad_words)
        return false;

    last_quad = quad_words;
    while (last_quad > first_quad && new64[last_quad - 1] == old64[last_quad - 1])
        last_quad--;

    *left = first_quad << 2;
    *right = (last_quad << 2) - 1;

    return true;
}

static void st7796s_update_debug_stats(unsigned int mode,
			       unsigned int width,
			       unsigned int height,
			       unsigned int rects,
			       unsigned long area,
			       unsigned long bytes,
			       unsigned long analyze_us,
			       unsigned long lcd_us,
			       unsigned long update_us,
			       unsigned int msgs)
{
	st7796s_debug_last_mode = mode;
	st7796s_debug_last_width = width;
	st7796s_debug_last_height = height;
	st7796s_debug_last_rects = rects;
	st7796s_debug_last_area = area;
	st7796s_debug_last_bytes = bytes;
	st7796s_debug_last_analyze_us = analyze_us;
	st7796s_debug_last_lcd_us = lcd_us;
	st7796s_debug_last_update_us = update_us;
	st7796s_debug_last_msgs = msgs;
	st7796s_avgupd_push(update_us);
}



static int st7796s_ensure_bbox_txbuf(struct st7796s_optim_state *state, size_t len)
{
	u8 *newbuf;

	if (state->bbox_txbuf && state->bbox_txbuf_len >= len)
		return 0;

	newbuf = vzalloc(len);
	if (!newbuf)
		return -ENOMEM;

	vfree(state->bbox_txbuf);
	state->bbox_txbuf = newbuf;
	state->bbox_txbuf_len = len;
	return 0;
}

static int st7796s_ensure_bbox_xfers(struct st7796s_optim_state *state, unsigned int nxfers)
{
	struct spi_transfer *newxfers;

	if (state->bbox_xfers && state->bbox_xfers_cap >= nxfers)
		return 0;

	newxfers = krealloc(state->bbox_xfers, sizeof(*newxfers) * nxfers, GFP_KERNEL);
	if (!newxfers)
		return -ENOMEM;

	state->bbox_xfers = newxfers;
	state->bbox_xfers_cap = nxfers;
	return 0;
}

static void st7796s_pack_rect_to_txbuf(u8 *dst, unsigned int row_bytes,
			       const u8 *vmem, unsigned int stride,
			       unsigned int x_start, unsigned int x_off,
			       unsigned int y_start, unsigned int width,
			       unsigned int height,
			       bool for_16bpw)
{
	unsigned int y;
	const u8 *src = vmem + (size_t)y_start * stride +
		(((size_t)x_start + x_off) << 1);
	(void)width;
	(void)for_16bpw;

	for (y = 0; y < height; y++) {
		memcpy(dst + (size_t)y * row_bytes,
		       src + (size_t)y * stride,
		       row_bytes);
	}
}

static int st7796s_write_buf_one_message(struct fbtft_par *par,
			       const void *buf,
			       size_t len,
			       unsigned int row_bytes)
{
	struct st7796s_optim_state *state = st7796s_get_state(par);
	struct spi_message msg;
	struct spi_transfer stack_xfers[8];
	struct spi_transfer *xfers = stack_xfers;
	size_t chunk_len;
	unsigned int chunks;
	unsigned int nxfers;
	unsigned int idx = 0;
	size_t off = 0;
	int ret;
	u8 startbyte_buf;
	bool use_16bpw;

	if (!len)
		return 0;

	if (!par->spi)
		return par->fbtftops.write(par, (void *)buf, len);

	chunk_len = st7796s_bbox_chunk_bytes;
	if (!chunk_len)
		chunk_len = par->txbuf.len ? par->txbuf.len : len;

	if (row_bytes) {
		if (chunk_len < row_bytes)
			chunk_len = row_bytes;
		else
			chunk_len = (chunk_len / row_bytes) * row_bytes;
	}

	if (!chunk_len)
		chunk_len = len;
	if (chunk_len > len)
		chunk_len = len;

	chunks = DIV_ROUND_UP(len, chunk_len);
	nxfers = chunks + (par->startbyte ? 1U : 0U);

	if (nxfers > ARRAY_SIZE(stack_xfers)) {
		if (!state)
			return -ENODEV;
		ret = st7796s_ensure_bbox_xfers(state, nxfers);
		if (ret < 0)
			return ret;
		xfers = state->bbox_xfers;
	}

	memset(xfers, 0, sizeof(*xfers) * nxfers);
	use_16bpw = state && state->bbox_try_16bpw && !(len & 1) && !(chunk_len & 1);

	retry_8bit:
	spi_message_init(&msg);
	idx = 0;
	off = 0;

	if (par->gpio.dc)
		gpiod_set_value(par->gpio.dc, 1);

	if (par->startbyte) {
		startbyte_buf = par->startbyte | 0x2;
		xfers[idx].tx_buf = &startbyte_buf;
		xfers[idx].len = 1;
		xfers[idx].bits_per_word = 8;
		spi_message_add_tail(&xfers[idx], &msg);
		idx++;
	}

	while (off < len) {
		size_t this_len = min(chunk_len, len - off);
		xfers[idx].tx_buf = (const u8 *)buf + off;
		xfers[idx].len = this_len;
		if (use_16bpw)
			xfers[idx].bits_per_word = 16;
		spi_message_add_tail(&xfers[idx], &msg);
		off += this_len;
		idx++;
	}

	ret = spi_sync(par->spi, &msg);
	if (ret == -EINVAL && use_16bpw) {
		use_16bpw = false;
		if (state)
			state->bbox_try_16bpw = false;
		goto retry_8bit;
	}

	return ret;
}

static int st7796s_write_rect_one_message(struct fbtft_par *par,
			      const u8 *src_vmem,
			      unsigned int x_start,
			      unsigned int y_start,
			      unsigned int x_end,
			      unsigned int y_end,
			      unsigned int *msgs_out)
{
	struct fb_info *info = par->info;
	struct st7796s_optim_state *state = st7796s_get_state(par);
	const u8 *vmem = src_vmem ? src_vmem : (const u8 *)info->screen_base;
	unsigned int stride = info->fix.line_length;
	unsigned int width = x_end - x_start + 1;
	unsigned int height = y_end - y_start + 1;
	unsigned int stripe_width;
	unsigned int remaining;
	unsigned int total_msgs = 0;
	int ret;

	if (!state)
		return -ENODEV;

	if (!height || !width)
		return 0;

	stripe_width = st7796s_bbox_chunk_bytes / (height << 1);
	if (!stripe_width)
		stripe_width = 1;
	if (stripe_width > width)
		stripe_width = width;

	ret = st7796s_ensure_bbox_txbuf(state, (size_t)stripe_width * height * 2);
	if (ret < 0)
		return ret;

	for (remaining = 0; remaining < width; remaining += stripe_width) {
		unsigned int this_w = min(stripe_width, width - remaining);
		unsigned int x_off = remaining;
		unsigned int row_bytes = this_w << 1;
		size_t total_bytes = (size_t)row_bytes * height;
		u8 *dst = state->bbox_txbuf;

		st7796s_pack_rect_to_txbuf(dst, row_bytes, vmem, stride,
					 x_start, x_off, y_start, this_w, height,
					 state && state->bbox_try_16bpw);

		par->fbtftops.set_addr_win(par,
					  x_start + x_off,
					  y_start,
					  x_start + x_off + this_w - 1,
					  y_end);
		ret = st7796s_write_buf_one_message(par, dst, total_bytes, row_bytes);
		if (ret < 0)
			return ret;
		total_msgs++;
	}

	if (!total_msgs)
		total_msgs = 1;
	if (msgs_out)
		*msgs_out = total_msgs;
	return 0;
}

static int st7796s_write_pixels(struct fbtft_par *par,
			 const u16 *src16,
			 unsigned int pixels)
{
	u16 *txbuf16;
	unsigned int tx_pixels;
	size_t startbyte_size = 0;
	int ret;

	if (!pixels)
		return 0;

	if (par->gpio.dc)
		gpiod_set_value(par->gpio.dc, 1);

	if (!par->txbuf.buf)
		return par->fbtftops.write(par, (void *)src16, (size_t)pixels << 1);

	txbuf16 = (u16 *)par->txbuf.buf;
	tx_pixels = par->txbuf.len >> 1;

	if (par->startbyte) {
		if (par->txbuf.len < 3)
			return -EINVAL;
		*(u8 *)par->txbuf.buf = par->startbyte | 0x2;
		txbuf16 = (u16 *)((u8 *)par->txbuf.buf + 1);
		tx_pixels = (par->txbuf.len - 1) >> 1;
		startbyte_size = 1;
	}

	while (pixels) {
		unsigned int chunk = min(pixels, tx_pixels);
		unsigned int i;

		for (i = 0; i < chunk; i++)
			txbuf16[i] = cpu_to_be16(src16[i]);

		ret = par->fbtftops.write(par, par->txbuf.buf,
					 startbyte_size + ((size_t)chunk << 1));
		if (ret < 0)
			return ret;

		src16 += chunk;
		pixels -= chunk;
	}

	return 0;
}


static int st7796s_fill_color_rect(struct fbtft_par *par,
				 unsigned int x_start,
				 unsigned int y_start,
				 unsigned int x_end,
				 unsigned int y_end,
				 u16 color)
{
	unsigned int width = x_end - x_start + 1;
	unsigned int height = y_end - y_start + 1;
	unsigned int pixels = width * height;
	int ret;

	par->fbtftops.set_addr_win(par, x_start, y_start, x_end, y_end);

	while (pixels) {
		u16 chunk_buf[64];
		unsigned int chunk = min(pixels, (unsigned int)ARRAY_SIZE(chunk_buf));
		unsigned int i;

		for (i = 0; i < chunk; i++)
			chunk_buf[i] = color;

		ret = st7796s_write_pixels(par, chunk_buf, chunk);
		if (ret < 0)
			return ret;

		pixels -= chunk;
	}

	return 0;
}

static int st7796s_draw_debug_border(struct fbtft_par *par,
				 unsigned int x_start,
				 unsigned int y_start,
				 unsigned int x_end,
				 unsigned int y_end)
{
	static const u16 red = 0xF800;
	int ret;

	if (!st7796s_debug_border_enabled())
		return 0;

	ret = st7796s_fill_color_rect(par, x_start, y_start, x_end, y_start, red);
	if (ret < 0)
		return ret;

	if (y_end > y_start) {
		ret = st7796s_fill_color_rect(par, x_start, y_end, x_end, y_end, red);
		if (ret < 0)
			return ret;
	}

	if (y_end > y_start + 1) {
		ret = st7796s_fill_color_rect(par, x_start, y_start + 1, x_start, y_end - 1, red);
		if (ret < 0)
			return ret;

		if (x_end > x_start) {
			ret = st7796s_fill_color_rect(par, x_end, y_start + 1, x_end, y_end - 1, red);
			if (ret < 0)
				return ret;
		}
	}

	return 0;
}

static int st7796s_emit_rect(struct fbtft_par *par,
			       const u8 *vmem,
			       u8 *shadow,
			       unsigned int stride,
			       unsigned int x_start,
			       unsigned int y_start,
			       unsigned int x_end,
			       unsigned int y_end,
			       unsigned long *bytes_sent,
			       unsigned int *msgs_out)
{
	int ret;
	unsigned int rect_msgs = 0;

	/*
	 * All partial-update methods benefit from the optimized rect transport:
	 * keep the current analysis logic, but always emit the resulting rect
	 * through the one-message / striped sender. This preserves the amount of
	 * pixel data while greatly reducing per-row transfer overhead.
	 */
	ret = st7796s_write_rect_one_message(par, vmem, x_start, y_start, x_end, y_end,
					   &rect_msgs);
	if (ret < 0)
		return ret;

	if (msgs_out)
		*msgs_out = rect_msgs;

	*bytes_sent += (unsigned long)(x_end - x_start + 1) *
		      (unsigned long)(y_end - y_start + 1) * 2UL;


	st7796s_copy_rect_to_shadow(vmem, shadow, stride, x_start, y_start,
				       x_end - x_start + 1, y_end - y_start + 1);

	return 0;
}


static void st7796s_flush_region(struct fbtft_par *par,
			   const u8 *vmem,
			   unsigned int start_line,
			   unsigned int end_line)
{
	struct fb_info *info = par->info;
	struct st7796s_optim_state *state;
	u8 *shadow;
	unsigned int xres;
	unsigned int yres;
	unsigned int stride;
	unsigned int y;
	unsigned int x_min = UINT_MAX;
	unsigned int x_max = 0;
	unsigned int y_min = UINT_MAX;
	unsigned int y_max = 0;
	unsigned int method;
	bool dbg_stats;
	bool dbg_border;
	int ret;
	ktime_t t_analyze_start;
	ktime_t t_lcd_start;
	unsigned long lcd_us = 0;
	unsigned long analyze_us = 0;
	unsigned long bytes_sent = 0;
	unsigned int rect_count = 0;
	unsigned int debug_msgs = 0;
	unsigned int total_msgs = 0;

	t_analyze_start = ktime_get();
	dbg_stats = st7796s_debug_stats_enabled();
	dbg_border = st7796s_debug_border_enabled();

	if (!info || !info->screen_base)
		return;

	if (start_line > end_line) {
		start_line = 0;
		end_line = info->var.yres - 1;
	}

	yres = info->var.yres;
	if (!yres)
		return;

	if (start_line >= yres)
		start_line = yres - 1;
	if (end_line >= yres)
		end_line = yres - 1;

	ret = st7796s_alloc_shadow(par);
	if (ret < 0)
		return;

	state = st7796s_get_state(par);
	if (!state || !state->shadow)
		return;

	shadow = state->shadow;
	xres = info->var.xres;
	stride = info->fix.line_length;
    method = min_t(unsigned int, st7796s_update_method, ST7796S_UPDATE_SPLIT);

    if (method == ST7796S_UPDATE_DEFAULT) {
		unsigned int native_height = end_line - start_line + 1;

		analyze_us = 0;
		if (dbg_stats)
			t_lcd_start = ktime_get();

		ret = st7796s_emit_rect(par, vmem, shadow, stride,
				       0, start_line, xres - 1, end_line, &bytes_sent, &debug_msgs);
		if (ret < 0)
			return;

		total_msgs += debug_msgs;
		rect_count = 1;

		if (dbg_stats) {
			lcd_us = (unsigned long)ktime_us_delta(ktime_get(), t_lcd_start);
			st7796s_update_debug_stats((start_line == 0 && end_line == yres - 1) ? 2 : 1,
					       xres, native_height, rect_count,
					       (unsigned long)xres * (unsigned long)native_height,
					       bytes_sent, analyze_us, lcd_us, analyze_us + lcd_us,
					       total_msgs ? total_msgs : (bytes_sent ? 1U : 0U));
		}
		if (dbg_border)
			st7796s_draw_debug_border(par, 0, start_line, xres - 1, end_line);
		return;
    }

    if (!state->shadow_valid) {
		if (dbg_stats)
			t_lcd_start = ktime_get();

		ret = st7796s_emit_rect(par, vmem, shadow, stride,
				       0, 0, xres - 1, yres - 1, &bytes_sent, &debug_msgs);
		if (ret < 0)
			return;

		total_msgs += debug_msgs;
		state->shadow_valid = true;

		if (dbg_stats) {
			analyze_us = 0;
			lcd_us = (unsigned long)ktime_us_delta(ktime_get(), t_lcd_start);
			st7796s_update_debug_stats(2, xres, yres, 1, (unsigned long)xres * (unsigned long)yres,
					       bytes_sent, analyze_us, lcd_us, analyze_us + lcd_us,
					       total_msgs ? total_msgs : (bytes_sent ? 1U : 0U));
		}

		if (dbg_border)
			st7796s_draw_debug_border(par, 0, 0, xres - 1, yres - 1);
		return;
    }

    if (method == ST7796S_UPDATE_BOUNDING_BOX) {
        /*
         * Bounding-box method: compute a single rectangle that
         * encompasses all changed 64-bit words and emit it in one go.
         * Horizontal granularity is four pixels.
         */
        for (y = start_line; y <= end_line; y++) {
            const u8 *new_row = vmem + (size_t)y * stride;
            const u8 *old_row = shadow + (size_t)y * stride;
            unsigned int left;
            unsigned int right;

            if (!st7796s_scan_line_diff(new_row, old_row, xres, &left, &right))
                continue;

            if (y_min == UINT_MAX)
                y_min = y;
            y_max = y;
            if (left < x_min)
                x_min = left;
            if (right > x_max)
                x_max = right;
        }

        if (y_min == UINT_MAX)
            return;

        analyze_us = (unsigned long)ktime_us_delta(ktime_get(), t_analyze_start);

        if (dbg_stats)
            t_lcd_start = ktime_get();

        ret = st7796s_emit_rect(par, vmem, shadow, stride,
                       x_min, y_min, x_max, y_max, &bytes_sent,
                       &debug_msgs);
        if (ret < 0)
            return;

        total_msgs += debug_msgs;
        rect_count = 1;

        if (dbg_stats) {
            lcd_us = (unsigned long)ktime_us_delta(ktime_get(), t_lcd_start);
            st7796s_update_debug_stats(1,
                                       x_max - x_min + 1,
                                       y_max - y_min + 1,
                                       rect_count,
                                       (unsigned long)(x_max - x_min + 1) * (unsigned long)(y_max - y_min + 1),
                                       bytes_sent,
                                       analyze_us,
                                       lcd_us,
                                       analyze_us + lcd_us,
                                       total_msgs ? total_msgs : (bytes_sent ? 1U : 0U));
        }
        if (dbg_border)
            st7796s_draw_debug_border(par, x_min, y_min, x_max, y_max);
        return;
    }

    /*
     * Split method: group changed pixels into clusters that are closer
     * together than ST7796S_SPLIT_THRESHOLD pixels along both axes.
     * Each cluster will be uploaded as its own rectangle.  This helps
     * avoid merging far‑apart changes into a single bounding box,
     * reducing visible tearing.
     */
    {
        /*
         * Split method: allocate or reuse a cluster buffer.  We first
         * attempt to use the persistent cluster array stored in the
         * optimisation state.  If it is not available (e.g. due to
         * allocation failure during driver initialisation) we fall back
         * to a temporary array allocated on demand.  A flag tracks
         * whether the temporary array should be freed at the end.
         */
        struct st7796s_split_cluster *clusters = NULL;
        bool clusters_allocated = false;
        bool use_clusters = false;
        unsigned int cluster_count = 0;
        unsigned int global_x_min = UINT_MAX;
        unsigned int global_x_max = 0;
        unsigned int global_y_min = UINT_MAX;
        unsigned int global_y_max = 0;
        unsigned int i;      /* index variable reused in loops */
        unsigned int c_idx;  /* index for emitting clusters and borders */
        bool merged;

        /* Acquire the persistent cluster buffer if available */
        if (state->split_clusters) {
            clusters = state->split_clusters;
            use_clusters = true;
            /* Reset all cluster entries to zero */
            memset(clusters, 0,
                   sizeof(struct st7796s_split_cluster) * ST7796S_MAX_CLUSTERS);
        } else {
            /* Allocate a temporary cluster array as a fallback */
            clusters = kcalloc(ST7796S_MAX_CLUSTERS,
                               sizeof(struct st7796s_split_cluster),
                               GFP_KERNEL);
            if (clusters)
                use_clusters = true;
            clusters_allocated = clusters != NULL;
        }

        /*
         * Scan the modified region in a single pass per row. Each pass
         * both detects whether the row changed and builds contiguous runs
         * of changed 64-bit words. Horizontal granularity is fixed at
         * four pixels for both SPLIT and BBOX paths. Each run becomes a
         * segment participating in clustering. Global bounding is always
         * computed so that we can fall back to a single rectangle if no
         * cluster buffer is available.
         */
        for (y = start_line; y <= end_line; y++) {
            const u8 *new_row = vmem + (size_t)y * stride;
            const u8 *old_row = shadow + (size_t)y * stride;
            const u64 *row_new64 = (const u64 *)new_row;
            const u64 *row_old64 = (const u64 *)old_row;
            unsigned int quad_words = xres >> 2;
            bool in_seg = false;
            bool row_changed = false;
            unsigned int seg_left = 0;
            unsigned int seg_right = 0;
            unsigned int quad;

            /* Single pass: detect row changes and build segments together. */
            for (quad = 0; quad < quad_words; quad++) {
                if (row_new64[quad] != row_old64[quad]) {
                    row_changed = true;
                    if (!in_seg) {
                        seg_left = quad * 4;
                        seg_right = seg_left + 3;
                        in_seg = true;
                    } else {
                        seg_right = quad * 4 + 3;
                    }
                } else if (in_seg) {
                    if (global_y_min == UINT_MAX)
                        global_y_min = y;
                    if (y > global_y_max)
                        global_y_max = y;
                    if (seg_left < global_x_min)
                        global_x_min = seg_left;
                    if (seg_right > global_x_max)
                        global_x_max = seg_right;
                    if (use_clusters) {
                        merged = false;
                        for (i = 0; i < cluster_count; i++) {
                            unsigned int cx_min = clusters[i].x_min;
                            unsigned int cx_max = clusters[i].x_max;
                            unsigned int cy_min = clusters[i].y_min;
                            unsigned int cy_max = clusters[i].y_max;
                            unsigned int dx = 0;
                            unsigned int dy = 0;

                            if (seg_right < cx_min)
                                dx = cx_min - seg_right;
                            else if (seg_left > cx_max)
                                dx = seg_left - cx_max;

                            if (y < cy_min)
                                dy = cy_min - y;
                            else if (y > cy_max)
                                dy = y - cy_max;

                            if (dx < ST7796S_SPLIT_THRESHOLD &&
                                dy < ST7796S_SPLIT_THRESHOLD) {
                                if (seg_left < clusters[i].x_min)
                                    clusters[i].x_min = seg_left;
                                if (seg_right > clusters[i].x_max)
                                    clusters[i].x_max = seg_right;
                                if (y < clusters[i].y_min)
                                    clusters[i].y_min = y;
                                if (y > clusters[i].y_max)
                                    clusters[i].y_max = y;
                                merged = true;
                                break;
                            }
                        }
                        if (!merged) {
                            if (cluster_count < ST7796S_MAX_CLUSTERS) {
                                clusters[cluster_count].x_min = seg_left;
                                clusters[cluster_count].x_max = seg_right;
                                clusters[cluster_count].y_min = y;
                                clusters[cluster_count].y_max = y;
                                cluster_count++;
                            }
                        }
                    }
                    in_seg = false;
                }
            }

            if (!row_changed)
                continue;

            /* finalize any remaining segment at end of row */
            if (in_seg) {
                if (global_y_min == UINT_MAX)
                    global_y_min = y;
                if (y > global_y_max)
                    global_y_max = y;
                if (seg_left < global_x_min)
                    global_x_min = seg_left;
                if (seg_right > global_x_max)
                    global_x_max = seg_right;
                if (use_clusters) {
                    merged = false;
                    for (i = 0; i < cluster_count; i++) {
                        unsigned int cx_min = clusters[i].x_min;
                        unsigned int cx_max = clusters[i].x_max;
                        unsigned int cy_min = clusters[i].y_min;
                        unsigned int cy_max = clusters[i].y_max;
                        unsigned int dx = 0;
                        unsigned int dy = 0;
                        if (seg_right < cx_min)
                            dx = cx_min - seg_right;
                        else if (seg_left > cx_max)
                            dx = seg_left - cx_max;
                        if (y < cy_min)
                            dy = cy_min - y;
                        else if (y > cy_max)
                            dy = y - cy_max;
                        if (dx < ST7796S_SPLIT_THRESHOLD && dy < ST7796S_SPLIT_THRESHOLD) {
                            if (seg_left < clusters[i].x_min)
                                clusters[i].x_min = seg_left;
                            if (seg_right > clusters[i].x_max)
                                clusters[i].x_max = seg_right;
                            if (y < clusters[i].y_min)
                                clusters[i].y_min = y;
                            if (y > clusters[i].y_max)
                                clusters[i].y_max = y;
                            merged = true;
                            break;
                        }
                    }
                    if (!merged) {
                        if (cluster_count < ST7796S_MAX_CLUSTERS) {
                            clusters[cluster_count].x_min = seg_left;
                            clusters[cluster_count].x_max = seg_right;
                            clusters[cluster_count].y_min = y;
                            clusters[cluster_count].y_max = y;
                            cluster_count++;
                        }
                    }
                }
            }
        }

        /* If no pixels changed, nothing to do */
        if (global_y_min == UINT_MAX) {
            if (clusters_allocated)
                kfree(clusters);
            return;
        }

        analyze_us = (unsigned long)ktime_us_delta(ktime_get(), t_analyze_start);
        if (dbg_stats)
            t_lcd_start = ktime_get();

        if (use_clusters && cluster_count > 0) {
            /* Emit each cluster as its own rectangle */
            for (c_idx = 0; c_idx < cluster_count; c_idx++) {
                ret = st7796s_emit_rect(par, vmem, shadow, stride,
                               clusters[c_idx].x_min,
                               clusters[c_idx].y_min,
                               clusters[c_idx].x_max,
                               clusters[c_idx].y_max,
                               &bytes_sent,
                               &debug_msgs);
                if (ret < 0) {
                    if (clusters_allocated)
                        kfree(clusters);
                    return;
                }
                total_msgs += debug_msgs;
            }
            rect_count = cluster_count;

            if (dbg_stats) {
                lcd_us = (unsigned long)ktime_us_delta(ktime_get(), t_lcd_start);
                st7796s_update_debug_stats(1,
                                           global_x_max - global_x_min + 1,
                                           global_y_max - global_y_min + 1,
                                           rect_count,
                                           (unsigned long)(global_x_max - global_x_min + 1) *
                                           (unsigned long)(global_y_max - global_y_min + 1),
                                           bytes_sent,
                                           analyze_us,
                                           lcd_us,
                                           analyze_us + lcd_us,
                                           total_msgs ? total_msgs : (bytes_sent ? 1U : 0U));
            }
            if (dbg_border) {
                for (c_idx = 0; c_idx < cluster_count; c_idx++) {
                    st7796s_draw_debug_border(par,
                                              clusters[c_idx].x_min,
                                              clusters[c_idx].y_min,
                                              clusters[c_idx].x_max,
                                              clusters[c_idx].y_max);
                }
            }
            if (clusters_allocated)
                kfree(clusters);
            return;
        }

        /* Fall back to single rectangle (bounding-box) if clusters unavailable or no clusters built */
        ret = st7796s_emit_rect(par, vmem, shadow, stride,
                               global_x_min,
                               global_y_min,
                               global_x_max,
                               global_y_max,
                               &bytes_sent,
                               &debug_msgs);
        if (clusters_allocated)
            kfree(clusters);
        if (ret < 0)
            return;
        total_msgs += debug_msgs;
        rect_count = 1;
        if (dbg_stats) {
            lcd_us = (unsigned long)ktime_us_delta(ktime_get(), t_lcd_start);
            st7796s_update_debug_stats(1,
                                       global_x_max - global_x_min + 1,
                                       global_y_max - global_y_min + 1,
                                       rect_count,
                                       (unsigned long)(global_x_max - global_x_min + 1) *
                                       (unsigned long)(global_y_max - global_y_min + 1),
                                       bytes_sent,
                                       analyze_us,
                                       lcd_us,
                                       analyze_us + lcd_us,
                                       total_msgs ? total_msgs : (bytes_sent ? 1U : 0U));
        }
        if (dbg_border)
            st7796s_draw_debug_border(par, global_x_min, global_y_min, global_x_max, global_y_max);
        return;
    }

}

static void st7796s_schedule_present_locked(struct st7796s_optim_state *state)
{
	u64 now_ns, interval_ns, next_ns, delay_ns;

	if (!state || !state->pending_count || state->timer_active ||
	    state->work_queued || state->work_running)
		return;

	if (!st7796s_fps_max) {
		state->work_queued = true;
		queue_work(system_wq, &state->frame_work);
		return;
	}

	interval_ns = div_u64(NSEC_PER_SEC, st7796s_fps_max);
	now_ns = ktime_get_ns();
	next_ns = state->last_flush_ns ? state->last_flush_ns + interval_ns : now_ns;

	if (next_ns <= now_ns) {
		state->work_queued = true;
		queue_work(system_wq, &state->frame_work);
		return;
	}

	delay_ns = next_ns - now_ns;
	state->timer_active = true;
	hrtimer_start(&state->frame_timer, ns_to_ktime(delay_ns), HRTIMER_MODE_REL);
}

static enum hrtimer_restart st7796s_frame_timer_cb(struct hrtimer *timer)
{
	struct st7796s_optim_state *state =
		container_of(timer, struct st7796s_optim_state, frame_timer);
	unsigned long flags;

	spin_lock_irqsave(&state->pending_lock, flags);
	state->timer_active = false;
	if (state->pending_count && !state->work_queued) {
		state->work_queued = true;
		queue_work(system_wq, &state->frame_work);
	}
	spin_unlock_irqrestore(&state->pending_lock, flags);

	return HRTIMER_NORESTART;
}

static void st7796s_frame_work_fn(struct work_struct *work)
{
	struct st7796s_optim_state *state =
		container_of(work, struct st7796s_optim_state, frame_work);
	unsigned long flags;
	unsigned int start_lines[ST7796S_MAX_PENDING_RANGES];
	unsigned int end_lines[ST7796S_MAX_PENDING_RANGES];
	unsigned int i, count;
	struct fbtft_par *par;
	struct fb_info *info;

	spin_lock_irqsave(&state->pending_lock, flags);
	state->work_queued = false;
	if (!state->pending_count || !state->par || !state->par->info) {
		state->work_running = false;
		spin_unlock_irqrestore(&state->pending_lock, flags);
		return;
	}

	state->work_running = true;
	count = state->pending_count;
	for (i = 0; i < count; i++) {
		start_lines[i] = state->pending_start[i];
		end_lines[i] = state->pending_end[i];
	}
	state->pending_count = 0;
	par = state->par;
	info = par->info;
	spin_unlock_irqrestore(&state->pending_lock, flags);

	mutex_lock(&state->flush_lock);

	if (!state->shadow_valid) {
		unsigned int full_end = info->var.yres ? info->var.yres - 1 : 0;
		unsigned int full_start = 0;

		st7796s_snapshot_ranges(state, info, &full_start, &full_end, 1);
		st7796s_flush_region(par, state->present, 0, full_end);
	} else {
		bool any_diff;

		any_diff = st7796s_snapshot_ranges(state, info, start_lines, end_lines, count);
		if (any_diff) {
			for (i = 0; i < count; i++)
				st7796s_flush_region(par, state->present, start_lines[i], end_lines[i]);
		}
	}

	mutex_unlock(&state->flush_lock);

	spin_lock_irqsave(&state->pending_lock, flags);
	state->last_flush_ns = ktime_get_ns();
	state->work_running = false;
	st7796s_schedule_present_locked(state);
	spin_unlock_irqrestore(&state->pending_lock, flags);
}

static void st7796s_update_display(struct fbtft_par *par,
			   unsigned int start_line,
			   unsigned int end_line)
{
	struct st7796s_optim_state *state;
	unsigned int yres;
	unsigned long flags;

	if (!par || !par->info)
		return;

	st7796s_debug_fps_push_event();

	if (st7796s_alloc_shadow(par) < 0)
		return;

	state = st7796s_get_state(par);
	if (!state)
		return;

	yres = par->info->var.yres;
	if (!yres)
		return;

	if (start_line > end_line) {
		start_line = 0;
		end_line = yres - 1;
	}

	if (start_line >= yres)
		start_line = yres - 1;
	if (end_line >= yres)
		end_line = yres - 1;

	spin_lock_irqsave(&state->pending_lock, flags);
	st7796s_add_pending_range_locked(state, start_line, end_line);
	st7796s_schedule_present_locked(state);
	spin_unlock_irqrestore(&state->pending_lock, flags);
}

/**
 * init_display() - initialize the display controller
 */
static int init_display(struct fbtft_par *par)
{
	uint8_t madctrl_data;
	int ret;


	ret = st7796s_alloc_shadow(par);
	if (ret < 0)
		return ret;

	if (st7796s_bl_gpio < 0 && par->info && par->info->device && par->info->device->of_node) {
		enum of_gpio_flags flags;
		int gpio;

		gpio = of_get_named_gpio_flags(par->info->device->of_node, "bl-gpios", 0, &flags);
		if (gpio_is_valid(gpio)) {
			st7796s_bl_gpio = gpio;
			st7796s_bl_active_high = !(flags & OF_GPIO_ACTIVE_LOW);

			if (gpio_request(st7796s_bl_gpio, "st7796s-bl") == 0) {
				gpio_direction_output(st7796s_bl_gpio,
						      st7796s_bl_active_high ? 1 : 0);
			} else {
				st7796s_bl_gpio = -1;
			}
		}
	}

	if (st7796s_rst_gpio < 0 && par->info && par->info->device && par->info->device->of_node) {
		enum of_gpio_flags flags;
		int gpio;

		gpio = of_get_named_gpio_flags(par->info->device->of_node, "reset-gpios", 0, &flags);
		if (gpio_is_valid(gpio)) {
			st7796s_rst_gpio = gpio;
			st7796s_rst_active_high = !(flags & OF_GPIO_ACTIVE_LOW);

			if (gpio_request(st7796s_rst_gpio, "st7796s-rst") == 0) {
				gpio_direction_output(st7796s_rst_gpio,
						      st7796s_rst_active_high ? 1 : 0);
			} else {
				st7796s_rst_gpio = -1;
			}
		}
	}

	write_reg(par, ST7796S_SWRESET);
	mdelay(100);

	write_reg(par, ST7796S_SLPOUT);
	mdelay(20);

	write_reg(par, ST7796S_CSCON, 0x00C3);
	write_reg(par, ST7796S_CSCON, 0x0096);

	switch (par->pdata->rotate) {
	case 90:
		madctrl_data = TFT_ROTATE_90;
		break;
	case 180:
		madctrl_data = TFT_ROTATE_180;
		break;
	case 270:
		madctrl_data = TFT_ROTATE_270;
		break;
	default:
		madctrl_data = TFT_NO_ROTATION;
		break;
	}

	madctrl_data |= ST7796S_COLOR;


	write_reg(par, ST7796S_MADCTL, madctrl_data);
	write_reg(par, ST7796S_COLMOD, 0x0055);

	write_reg(par, ST7796S_DIC, 0x0001);
	write_reg(par, ST7796S_EM, 0x00C6);

	write_reg(par, ST7796S_PWR2, 0x0015);
	write_reg(par, ST7796S_PWR3, 0x00AF);
	write_reg(par, ST7796S_VCMPCTL, 0x0022);
	write_reg(par, ST7796S_VCMOST, 0x0000);
	write_reg(par, ST7796S_DOCA, 0x0040, 0x008A, 0x0000, 0x0000,
		  0x0029, 0x0019, 0x00A5, 0x0033);

	write_reg(par, ST7796S_PGC, 0x00F0, 0x0004, 0x0008, 0x0009, 0x0008,
		  0x0015, 0x002F, 0x0042, 0x0046, 0x0028, 0x0015, 0x0016,
		  0x0029, 0x002D);
	write_reg(par, ST7796S_NGC, 0x00F0, 0x0004, 0x0009, 0x0009, 0x0008,
		  0x0015, 0x002E, 0x0046, 0x0046, 0x0028, 0x0015, 0x0015,
		  0x0029, 0x002D);

	write_reg(par, ST7796S_NORON);

	write_reg(par, ST7796S_WRCTRLD, 0x0024);
	write_reg(par, ST7796S_CSCON, 0x003C);
	write_reg(par, ST7796S_CSCON, 0x0069);

	write_reg(par, ST7796S_INVON);
	write_reg(par, ST7796S_DISPON);

	st7796s_set_bl(1);

	return 0;
}

/**
 * blank() - blank the display
 */
static int blank(struct fbtft_par *par, bool on)
{
	struct st7796s_optim_state *state = st7796s_get_state(par);

	if (state)
		mutex_lock(&state->flush_lock);

	if (on) {
		st7796s_set_bl(0);
		write_reg(par, ST7796S_DISPOFF);
	} else {
		write_reg(par, ST7796S_DISPON);
		st7796s_set_bl(1);
	}

	if (state)
		mutex_unlock(&state->flush_lock);

	return 0;
}

static void st7796s_unregister(struct fbtft_par *par)
{
	write_reg(par, ST7796S_DISPOFF);
	st7796s_set_bl(0);
	st7796s_free_shadow(par);

	gpio_direction_output(55, 0);
}

static struct fbtft_display display = {
	.regwidth = 8,
	.width = 480,
	.height = 320,
	.txbuflen = 4096,
	.fps = 60,
	.fbtftops = {
		.init_display = init_display,
		.blank = blank,
		.unregister_backlight = st7796s_unregister,
		.update_display = st7796s_update_display,
	},
};

FBTFT_REGISTER_DRIVER(DRVNAME, "sitronix,st7796s", &display);

MODULE_ALIAS("spi:" DRVNAME);
MODULE_ALIAS("platform:" DRVNAME);
MODULE_ALIAS("spi:st7796s");
MODULE_ALIAS("platform:st7796s");

MODULE_AUTHOR("bartek@env.pl");
MODULE_DESCRIPTION("FB driver for the ST7796S LCD Controller");
MODULE_LICENSE("GPL");
