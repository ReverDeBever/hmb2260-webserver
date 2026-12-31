// SPDX-License-Identifier: GPL-2.0-only
/*
 * HDMI test driver for the Arcadyan HMB2260 (Broadcom BCM7241B0).
 *
 * Path of a pixel: memory -> GFD_0 (graphics feeder) -> CMP_0 (compositor) ->
 * VEC (video timing) -> HDMI_TX -> HDMI_TX_PHY -> connector. RDC replays a list of
 * register writes (a "RUL") at every vertical sync, which keeps the feeder going.
 *
 * Reduced from bcm7429_fb.c of the bcm7429-linux port by Le Huy Manh Tan (GPL-2.0),
 * commit 7f16882: https://github.com/lehuymanhtan/bcm7429-linux
 * The register sequence and the tables in bcm7429_modes.h are that driver's. Different:
 *  - nothing is touched until a program asks for it with HMB_HDMI_START
 *  - it can only reach clock and display registers, and first checks that they answer
 *  - every step is reported on the serial console
 *  - only the InfoFrame about the picture is sent, and its memory is cleared first: it
 *    holds random data after power-up, which the original sends out in 720p
 *  - no scaling, video plane or YUV
 * Linux's text console (fbcon) can draw on it. For that the kernel uses cached memory, which is
 * written back after every change, and scrolls by moving the start address. Programs that map
 * /dev/fb0 get uncached memory, so they need not care.
 */
#include <linux/delay.h>
#include <linux/fb.h>
#include <linux/gfp.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include <asm/cacheflush.h>

#include "hmb_hdmi.h"
#include "bcm7429_modes.h"

#define RDC		0x10602000U
#define RDC_DESC(n)	(RDC + 0x200 + (n) * 0x10)
#define GFD_HW_CONFIG	0x10641004U
#define HDMI_SW_RESET	0x106a0834U
#define HDMI_PACKETS	0x106a08b0U	/* bit 16: on, bit n: send slot n */
#define HDMI_PACKETS_ON	0x106a08b8U	/* what is being sent now */
#define HDMI_SLOT(n)	(0x106a0c00U + (n) * 0x24)
#define HDMI_SLOTS	14
#define HDMI_HOTPLUG	0x106a098cU	/* bit 0: a screen is connected (found by experiment) */
#define CHIP_ID		0x10404000U

#define RUL_BYTES	0x10000U	/* last 64 KB of the reserved memory */
#define RUL_SLOT	0x1000U
#define RUL_NOP		0x2000U

/* The only registers this driver can reach */
static struct window {
	u32 start, size;
	bool writable;
	void __iomem *va;
} windows[] = {
	{ 0x10404000U, 0x00001000U, false },	/* SUN_TOP_CTRL: chip id */
	{ 0x10420000U, 0x00004000U, true },	/* CLKGEN, PLLs, rate manager */
	{ 0x10600000U, 0x000c0000U, true },	/* BVN, VEC, HDMI */
};

struct hdmi {
	struct device *dev;
	u32 __iomem *rul;
	phys_addr_t fb_phys, rul_phys;
	u32 fb_size;
	int slot;
	u32 __iomem *start_word;	/* where the active list holds the start address */
	u32 offset;			/* of the first visible line, for scrolling */
	struct mutex lock;
	struct hmb_hdmi_status st;
	u32 palette[16];
};

static unsigned int unmapped;	/* accesses outside the windows: must stay 0 */

static void __iomem *reg(u32 pa, bool write)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(windows); i++)
		if (pa >= windows[i].start && pa - windows[i].start < windows[i].size)
			return write && !windows[i].writable ? NULL : windows[i].va + (pa - windows[i].start);
	return NULL;
}

#ifdef CONFIG_HMB_HDMI_MOCK
/* Tests: registers are plain memory; mock_dead makes one address not answer */
static unsigned int mock_dead;
module_param(mock_dead, uint, 0644);
#endif

/*
 * Read that survives a bus error, for registers that do not exist or have no clock.
 * The kernel's get_dbe() is not enough here: the BMIPS5000 reports the error up to a few
 * instructions after the load (seen on the box: two), so all of those are covered.
 */
static int load(const u32 *p, u32 *val)
{
	u32 v;
	int err;

	asm volatile(
	"	.set	push\n"
	"	.set	noreorder\n"
	"	li	%0, %3\n"
	"1:	lw	%1, %2\n"
	"2:	move	%1, %1\n"		/* waits for the value */
	"3:	sync\n"
	"4:	nop\n"
	"5:	nop\n"
	"6:	nop\n"
	"7:	nop\n"
	"	move	%0, $0\n"
	"8:\n"
	"	.set	pop\n"
	"	.section .fixup,\"ax\"\n"
	"9:	move	%1, $0\n"
	"	j	8b\n"
	"	.previous\n"
	"	.section __dbe_table,\"a\"\n"
	"	.word	1b, 9b, 2b, 9b, 3b, 9b, 4b, 9b, 5b, 9b, 6b, 9b, 7b, 9b\n"
	"	.previous\n"
	: "=&r" (err), "=&r" (v) : "m" (*p), "i" (-EFAULT));
	*val = v;
	return err;
}

static int rd_safe(u32 pa, u32 *val)
{
	void __iomem *p = reg(pa, false);

	if (!p)
		return -EINVAL;
#ifdef CONFIG_HMB_HDMI_MOCK
	if (mock_dead && pa == mock_dead)
		return -EFAULT;
#endif
	return load((u32 __force *)p, val);
}

static u32 rd(u32 pa)
{
	void __iomem *p = reg(pa, false);

	return p ? __raw_readl(p) : (unmapped++, 0);
}

static void wr(u32 pa, u32 val)
{
	void __iomem *p = reg(pa, true);

	if (p)
		__raw_writel(val, p);
	else
		unmapped++;
}

static void rmw(u32 pa, u32 keep, u32 set)
{
	wr(pa, (rd(pa) & keep) | set);
}

/* ---- Start-up sequence --------------------------------------------------- */

struct pair { u32 reg, val; };

enum part { ALL, BEFORE_HDMI, HDMI_AND_AFTER };

static void table(const void *t, size_t n, enum part part)
{
	const struct pair *p = t;
	bool seen = false;

	for (; n--; p++) {
		if (p->reg >= 0x106a0000U && p->reg < 0x106b0000U)
			seen = true;
		if (part == BEFORE_HDMI && seen)
			break;
		if (part == HDMI_AND_AFTER && (!seen || p->reg == HDMI_SW_RESET))
			continue;
		wr(p->reg, p->val);
		if (p->reg == 0x106a0a84U || p->reg == 0x10423110U)
			udelay(200);
	}
}

/* Video timing, and the rate manager that makes the pixel clock */
static void timing(const void *t, size_t n)
{
	const struct pair *p = t;

	for (; n--; p++) {
		wr(p->reg, p->val);
		if (p->reg == 0x106a0ab0U && p->val == 1) {
			rmw(0x106a0a98U, 0xfcffffffU, 0x02000000U);
			rmw(0x106a0a90U, 0xc00fffffU, 0x2a300000U);
			rmw(0x106a0a9cU, 0xfffffff3U, 0x0000000cU);
			udelay(200);
			rmw(0x106a0a9cU, 0xfffffff3U, 0x00000000U);
			udelay(200);
		}
		if (p->reg == 0x10683680U)
			rmw(0x106a0b00U, 0xffffc000U, 0x00000900U);
	}
	wr(0x106a0ab0U, 0);
}

/* 720p: transmitter power, packets and sync settings that are not in the table */
static const struct pair hdmi_720p[] = {
	{ 0x106a0890U, 0x76235410 }, { 0x106a0a84U, 0x0000000b }, { 0x106a0a80U, 0x00000030 },
	{ 0x106a0a84U, 0x00000000 }, { 0x106a0a88U, 0xc3c0f03c }, { 0x106a0a8cU, 0x0009183c },
};

static const struct pair hdmi_720p_2[] = {
	{ 0x106a095cU, 0x00000003 }, { 0x106a08d8U, 0x006ec500 }, { 0x106a08dcU, 0x00dc0028 },
	{ 0x106a08e0U, 0x050502d0 }, { 0x106a08e4U, 0x00000014 }, { 0x106a08e8U, 0x050502d0 },
	{ 0x106a08ecU, 0x00000014 }, { 0x106a08f4U, 0x00000000 }, { 0x106a08d0U, 0x00000083 },
	{ 0x106a0874U, 0x00000000 }, { 0x106a08b0U, 0x00010010 }, { 0x106a0894U, 0x000000ff },
	{ 0x106a08acU, 0x21000403 }, { 0x106a08d4U, 0x000cb009 }, { 0x106a0960U, 0x00000010 },
	{ 0x106a095cU, 0x80000003 },
	/* AVI and audio InfoFrames */
	{ 0x106a0c24U, 0x000d0282 }, { 0x106a0c28U, 0x00a85172 }, { 0x106a0c2cU, 0x00000004 },
	{ 0x106a0c48U, 0x000a0184 }, { 0x106a0c4cU, 0x00000170 }, { 0x106a0c50U, 0x00000000 },
	{ 0x106a0c54U, 0x00000000 }, { 0x106a0c58U, 0x00000000 }, { 0x106a0c5cU, 0x00000000 },
	{ 0x106a0c60U, 0x00000000 }, { 0x106a0c64U, 0x00000000 }, { 0x106a0c68U, 0x00000000 },
	{ 0x106a08b0U, 0x0001001e },
	{ 0x106a0868U, 0x00002002 }, { 0x106a0868U, 0x00002042 },
	{ 0x106a0868U, 0x00006002 }, { 0x106a0868U, 0x00006042 },
};

/*
 * Tell the screen what it gets: YCbCr 4:4:4, BT.709, 16:9, and a computer picture that
 * must not be cropped at the edges (AVI InfoFrame, CEA-861).
 */
static void send_infoframe(struct hdmi *h, bool full)
{
	u8 p[17] = { 0x82, 2, 13, 0, 0x52, 0xa8, 0x80, full ? 16 : 4 };
	u32 slot = HDMI_SLOT(1), a;
	int i;

	wr(HDMI_PACKETS, 0x00010000);
	for (i = 0; i < 50 && rd(HDMI_PACKETS_ON) & 0xffff; i++)
		usleep_range(1000, 2000);
	if (rd(HDMI_PACKETS_ON) & 0xffff)
		dev_warn(h->dev, "InfoFrames did not stop: %08x\n", rd(HDMI_PACKETS_ON));
	for (a = HDMI_SLOT(0); a < HDMI_SLOT(HDMI_SLOTS); a += 4)
		wr(a, 0);

	for (i = 0; i < 17; i++)
		if (i != 3)
			p[3] -= p[i];			/* checksum: everything adds up to 0 */
	wr(slot, p[0] | p[1] << 8 | p[2] << 16);
	for (i = 0; i < 2; i++) {			/* 7 bytes in every 2 words */
		const u8 *b = p + 3 + i * 7;

		wr(slot + 4 + i * 8, b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24);
		wr(slot + 8 + i * 8, b[4] | b[5] << 8 | b[6] << 16);
	}
	wr(HDMI_PACKETS, 0x00010002);
}

static const u32 rgb_to_ycbcr709[15] = {
	0x05db, 0x13a6, 0x01fc, 0x0200, 0, 0xfcc5, 0xf52f, 0x0e0c, 0x1000, 0,
	0x0e0c, 0xf33b, 0xfeb8, 0x1000, 0,
};

static void emit(u32 __iomem *rul, int *k, u32 pa, u32 val)
{
	__raw_writel(0x01000000U, &rul[(*k)++]);	/* write one register */
	__raw_writel(pa, &rul[(*k)++]);
	__raw_writel(val, &rul[(*k)++]);
}

/* List for RDC: show the framebuffer full screen, 32-bit XRGB, not scaled */
static void show_plane(struct hdmi *h, u32 w, u32 height)
{
	u32 __iomem *rul = h->rul + (h->slot ^= 1) * (RUL_SLOT / 4);
	u32 pa = h->rul_phys + h->slot * RUL_SLOT, wh = w << 16 | height;
	int k = 0, i;

	emit(rul, &k, 0x10600030U, 0);		/* video feeder off */
	emit(rul, &k, 0x10622040U, 0xf);
	emit(rul, &k, 0x10622228U, 0xf);
	emit(rul, &k, 0x106420c4U, 0);

	emit(rul, &k, 0x10643018U, 8);		/* compositor */
	emit(rul, &k, 0x1064200cU, wh);
	emit(rul, &k, 0x10642010U, 0x00108080);	/* background: black in YCbCr */
	emit(rul, &k, 0x10642014U, 0x0002ff54);	/* graphics plane, opaque */
	emit(rul, &k, 0x10642018U, 0x000f0000);
	emit(rul, &k, 0x1064201cU, 0x000f0000);
	emit(rul, &k, 0x10642028U, 0);
	emit(rul, &k, 0x1064205cU, 0);
	emit(rul, &k, 0x10642080U, wh);
	emit(rul, &k, 0x10642084U, 0);
	emit(rul, &k, 0x10642088U, wh);
	emit(rul, &k, 0x1064208cU, 0);
	emit(rul, &k, 0x10642090U, 0);
	emit(rul, &k, 0x10642094U, 1);

	emit(rul, &k, 0x10641004U, 0x00002807);	/* graphics feeder */
	emit(rul, &k, 0x1064100cU, 0);
	emit(rul, &k, 0x10641014U, 0x00018888);	/* 8:8:8:8 */
	emit(rul, &k, 0x10641018U, 0x18100800);	/* X, R, G, B at bit 24, 16, 8, 0 */
	emit(rul, &k, 0x1064101cU, 0x20000 << 3);
	emit(rul, &k, 0x10641020U, 0);
	emit(rul, &k, 0x10641024U, 0);
	emit(rul, &k, 0x10641028U, 0);
	emit(rul, &k, 0x1064102cU, 0x00ff00ff);
	emit(rul, &k, 0x10641030U, 0);
	emit(rul, &k, 0x10641034U, 0);
	emit(rul, &k, 0x10641038U, 0);
	emit(rul, &k, 0x1064103cU, 0x0000ff00);
	emit(rul, &k, 0x10641040U, 0);
	emit(rul, &k, 0x10641044U, w);
	h->start_word = &rul[k + 2];
	emit(rul, &k, 0x10641048U, h->fb_phys + h->offset);
	emit(rul, &k, 0x1064104cU, 0);
	emit(rul, &k, 0x10641050U, w * 4);
	emit(rul, &k, 0x10641054U, 0);
	emit(rul, &k, 0x10641058U, 0);
	emit(rul, &k, 0x1064105cU, wh);
	emit(rul, &k, 0x106410f0U, 0);
	emit(rul, &k, 0x106410f4U, 0x10000000);
	emit(rul, &k, 0x106410f8U, 0);
	emit(rul, &k, 0x106410fcU, 0);
	for (i = 0; i < 15; i++)
		emit(rul, &k, 0x10641100U + i * 4, rgb_to_ycbcr709[i]);
	emit(rul, &k, 0x10641200U, 0x31);
	emit(rul, &k, 0x10641204U, height);
	emit(rul, &k, 0x10641208U, 0);
	emit(rul, &k, 0x1064120cU, 0x20000 << 3);
	emit(rul, &k, 0x10641210U, 0x10000000);
	emit(rul, &k, 0x10641214U, 0);
	emit(rul, &k, 0x10641218U, 0);
	emit(rul, &k, 0x1064121cU, 0);
	emit(rul, &k, 0x10641010U, 0x10);
	emit(rul, &k, 0x10641008U, 1);
	emit(rul, &k, 0x10642008U, 1);
	while (k & 7)
		__raw_writel(0, &rul[k++]);
	wmb();

	/* Descriptors 10 and 11: replay the list at every vertical sync */
	for (i = 0; i < 2; i++) {
		wr(RDC_DESC(10 + i) + 0, pa);
		wr(RDC_DESC(10 + i) + 4, (0x8e080000U + i * 0x10000U) | (k - 1));
		wr(RDC_DESC(10 + i) + 8, 1);
	}
	wmb();
}

static void rdc_disarm(struct hdmi *h)
{
	int d;

	for (d = 0; d < 16; d++)
		__raw_writel(0, &h->rul[RUL_NOP / 4 + d]);
	wmb();
	for (d = 0; d < 32; d++) {
		if (rd(RDC_DESC(d) + 4) & 0x80000000U) {
			wr(RDC_DESC(d) + 0, h->rul_phys + RUL_NOP);
			wr(RDC_DESC(d) + 4, 0x80fb0000U);
			wr(RDC_DESC(d) + 8, 1);
			udelay(200);
		}
		wr(RDC_DESC(d) + 4, 0x687f0000U);
		wr(RDC_DESC(d) + 0, 0);
	}
	mdelay(20);
}

static void clocks_on(void)
{
	table(bcm7429_display_clks, ARRAY_SIZE(bcm7429_display_clks), ALL);
	rmw(0x104202bcU, ~0x1fU, 0x1f);
	rmw(0x1042030cU, ~0x1fU, 0);
	rmw(0x1042031cU, ~0x03U, 3);
	rmw(0x10420340U, ~0x08U, 8);
	rmw(0x10420348U, ~0x01U, 0);
	rmw(0x10420424U, ~0x01U, 0);
}

static const struct { u32 pa; const char *name; } blocks[] = {
	{ 0x10422800U, "video PLL" }, { 0x10423110U, "rate manager" },
	{ RDC, "RDC" }, { 0x10620200U, "VNET" }, { GFD_HW_CONFIG, "GFD_0 feeder" },
	{ 0x1064200cU, "CMP_0 compositor" }, { 0x10680004U, "VEC timing" },
	{ HDMI_SW_RESET, "HDMI_TX" }, { 0x106a0a80U, "HDMI_TX PHY" },
};

static int blocks_answer(struct hdmi *h)
{
	int i, ret = 0;
	u32 v;

	h->st.failed = 0;
	for (i = 0; i < ARRAY_SIZE(blocks); i++) {
		if (rd_safe(blocks[i].pa, &v)) {
			dev_err(h->dev, "%s at %08x does not answer\n", blocks[i].name, blocks[i].pa);
			if (!h->st.failed)
				h->st.failed = blocks[i].pa;
			ret = -EIO;
		} else {
			dev_info(h->dev, "%s at %08x answers: %08x\n", blocks[i].name, blocks[i].pa, v);
		}
	}
	return ret;
}

static void fill_var(struct fb_var_screeninfo *var, bool full, u32 fb_size)
{
	u32 yoffset = var->yoffset, activate = var->activate;

	memset(var, 0, sizeof(*var));
	var->xres = var->xres_virtual = full ? 1920 : 1280;
	var->yres = full ? 1080 : 720;
	var->yres_virtual = max(fb_size / (var->xres * 4), var->yres);
	var->yoffset = yoffset + var->yres <= var->yres_virtual ? yoffset : 0;
	var->activate = activate;
	var->bits_per_pixel = 32;
	var->red.offset = 16;
	var->green.offset = 8;
	var->red.length = var->green.length = var->blue.length = 8;
	var->pixclock = full ? 6734 : 13468;
	var->left_margin = full ? 148 : 220;
	var->right_margin = full ? 88 : 110;
	var->upper_margin = full ? 36 : 20;
	var->lower_margin = full ? 4 : 5;
	var->hsync_len = full ? 44 : 40;
	var->vsync_len = 5;
}

/* Program the hardware for the mode in info->var */
static int start(struct fb_info *info)
{
	struct hdmi *h = info->par;
	bool full = info->var.xres == 1920;
	int i, ret;

	h->st.mode = full ? HMB_HDMI_1080P : HMB_HDMI_720P;
	h->st.running = 0;
	unmapped = 0;
	dev_info(h->dev, "starting %s\n", full ? "1080p" : "720p");

	/* Clocks first: a block without a clock cannot answer */
	clocks_on();
	udelay(200);
	ret = blocks_answer(h);
	if (ret)
		return ret;
	rdc_disarm(h);
	dev_info(h->dev, "clocks on, old display lists stopped\n");

	wr(HDMI_SW_RESET, 0x40000000U);
	udelay(200);
	wr(HDMI_SW_RESET, 0);
	udelay(200);

	if (full) {
		table(bcm7429_cpu_init_1080p, ARRAY_SIZE(bcm7429_cpu_init_1080p), BEFORE_HDMI);
		table(bcm7429_vnet_1080p, ARRAY_SIZE(bcm7429_vnet_1080p), ALL);
		timing(bcm7429_vec_rul_1080p, ARRAY_SIZE(bcm7429_vec_rul_1080p));
		table(bcm7429_cpu_init_1080p, ARRAY_SIZE(bcm7429_cpu_init_1080p), HDMI_AND_AFTER);
	} else {
		table(bcm7429_cpu_init_720p, ARRAY_SIZE(bcm7429_cpu_init_720p), BEFORE_HDMI);
		table(bcm7429_vnet_720p, ARRAY_SIZE(bcm7429_vnet_720p), ALL);
		timing(bcm7429_vec_rul_720p, ARRAY_SIZE(bcm7429_vec_rul_720p));
		table(bcm7429_cpu_init_720p, ARRAY_SIZE(bcm7429_cpu_init_720p), HDMI_AND_AFTER);
		for (i = 0; i < ARRAY_SIZE(hdmi_720p); i++) {
			wr(hdmi_720p[i].reg, hdmi_720p[i].val);
			if (hdmi_720p[i].reg == 0x106a0a84U)
				udelay(500);
		}
		rmw(0x106a0a90U, 0xc00fffffU, 0x2a300000U);
		for (i = 0; i < ARRAY_SIZE(hdmi_720p_2); i++)
			wr(hdmi_720p_2[i].reg, hdmi_720p_2[i].val);
	}
	send_infoframe(h, full);
	dev_info(h->dev, "timing and transmitter programmed; feeder config %08x\n", rd(GFD_HW_CONFIG));

	wr(RDC + 0x908, 0);
	mdelay(10);
	h->offset = info->var.yoffset * info->fix.line_length;
	show_plane(h, info->var.xres, info->var.yres);
	if (unmapped)
		dev_err(h->dev, "%u accesses outside the allowed registers were dropped\n", unmapped);
	h->st.running = 1;
	dev_info(h->dev, "showing %ux%u XRGB8888, %u bytes per line, from memory %08x\n",
		 info->var.xres, info->var.yres, info->fix.line_length, (u32)h->fb_phys);
	return 0;
}

static void stop(struct hdmi *h)
{
	if (!h->st.running)
		return;
	rdc_disarm(h);
	wr(0x106a0a84U, 0xff);			/* transmitter outputs in reset */
	wr(HDMI_SW_RESET, 0x40000000U);
	h->st.running = 0;
	dev_info(h->dev, "stopped\n");
}

/* ---- /dev/fb0 ------------------------------------------------------------ */

static int hdmi_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg)
{
	struct hdmi *h = info->par;
	void __user *p = (void __user *)arg;
	struct hmb_hdmi_reg r;
	int ret = 0;

	if (mutex_lock_interruptible(&h->lock))
		return -EINTR;
	switch (cmd) {
	case HMB_HDMI_START:
		ret = start(info);
		break;
	case HMB_HDMI_STOP:
		stop(h);
		break;
	case HMB_HDMI_STATUS:
		h->st.connected = !rd_safe(HDMI_HOTPLUG, &r.value) && r.value & 1;
		ret = copy_to_user(p, &h->st, sizeof(h->st)) ? -EFAULT : 0;
		break;
	case HMB_HDMI_READ:
	case HMB_HDMI_WRITE:
		if (copy_from_user(&r, p, sizeof(r))) {
			ret = -EFAULT;
		} else if (r.addr & 3 || !reg(r.addr, cmd == HMB_HDMI_WRITE)) {
			ret = -EINVAL;
		} else if (cmd == HMB_HDMI_WRITE) {
			wr(r.addr, r.value);
		} else {
			ret = rd_safe(r.addr, &r.value);
			if (!ret && copy_to_user(p, &r, sizeof(r)))
				ret = -EFAULT;
		}
		break;
	default:
		ret = -ENOTTY;
	}
	mutex_unlock(&h->lock);
	return ret;
}

/* Two modes: 1920x1080 for everything larger than 1280x720 */
static int hdmi_check_var(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct hdmi *h = info->par;
	bool full = var->xres > 1280 || var->yres > 720;

	if ((full ? 1920 * 1080 : 1280 * 720) * 4 > h->fb_size)
		return -ENOMEM;
	fill_var(var, full, h->fb_size);
	return 0;
}

/* Changes a running output at once; one that is off stays off until HMB_HDMI_START */
static int hdmi_set_par(struct fb_info *info)
{
	struct hdmi *h = info->par;
	int ret = 0;

	mutex_lock(&h->lock);
	info->fix.line_length = info->var.xres * 4;
	if (h->st.running && (h->st.mode == HMB_HDMI_1080P) != (info->var.xres == 1920))
		ret = start(info);
	mutex_unlock(&h->lock);
	return ret;
}

/* Scrolling: takes effect at the next vertical sync, when RDC replays the list */
static int hdmi_pan(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct hdmi *h = info->par;

	if (var->xoffset || var->yoffset + info->var.yres > info->var.yres_virtual)
		return -EINVAL;
	h->offset = var->yoffset * info->fix.line_length;
	if (h->st.running) {
		__raw_writel(h->fb_phys + h->offset, h->start_word);
		wmb();
	}
	return 0;
}

/* The display reads memory, not the cache: write back what the kernel has just drawn */
static void flush(struct fb_info *info, u32 x, u32 y, u32 w, u32 height)
{
	u32 pitch = info->fix.line_length;
	unsigned long line = (unsigned long)info->screen_buffer + y * pitch;

	if (!w || !height)
		return;
	if (w * 8 >= pitch) {
		dma_cache_wback_inv(line, height * pitch);
		return;
	}
	for (; height--; line += pitch)
		dma_cache_wback_inv(line + x * 4, w * 4);
}

static void hdmi_fillrect(struct fb_info *info, const struct fb_fillrect *r)
{
	sys_fillrect(info, r);
	flush(info, r->dx, r->dy, r->width, r->height);
}

static void hdmi_copyarea(struct fb_info *info, const struct fb_copyarea *a)
{
	sys_copyarea(info, a);
	flush(info, a->dx, a->dy, a->width, a->height);
}

static void hdmi_imageblit(struct fb_info *info, const struct fb_image *i)
{
	sys_imageblit(info, i);
	flush(info, i->dx, i->dy, i->width, i->height);
}

static ssize_t hdmi_write(struct fb_info *info, const char __user *buf, size_t len, loff_t *pos)
{
	unsigned long begin = *pos;
	ssize_t ret = fb_sys_write(info, buf, len, pos);

	if (ret > 0)
		dma_cache_wback_inv((unsigned long)info->screen_buffer + begin, ret);
	return ret;
}

static ssize_t hdmi_read(struct fb_info *info, char __user *buf, size_t len, loff_t *pos)
{
	/* Programs draw past the cache, so forget what it holds */
	dma_cache_wback_inv((unsigned long)info->screen_buffer, info->screen_size);
	return fb_sys_read(info, buf, len, pos);
}

static int hdmi_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
	vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
	return vm_iomap_memory(vma, info->fix.smem_start, info->fix.smem_len);
}

static int hdmi_setcolreg(unsigned int n, unsigned int r, unsigned int g, unsigned int b,
			  unsigned int t, struct fb_info *info)
{
	if (n >= 16)
		return -EINVAL;
	((u32 *)info->pseudo_palette)[n] = (r >> 8) << 16 | (g >> 8) << 8 | b >> 8;
	return 0;
}

static const struct fb_ops hdmi_ops = {
	.owner		= THIS_MODULE,
	.fb_read	= hdmi_read,
	.fb_write	= hdmi_write,
	.fb_fillrect	= hdmi_fillrect,
	.fb_copyarea	= hdmi_copyarea,
	.fb_imageblit	= hdmi_imageblit,
	.fb_mmap	= hdmi_mmap,
	.fb_ioctl	= hdmi_ioctl,
	.fb_check_var	= hdmi_check_var,
	.fb_set_par	= hdmi_set_par,
	.fb_pan_display	= hdmi_pan,
	.fb_setcolreg	= hdmi_setcolreg,
};

#ifndef CONFIG_HMB_HDMI_MOCK
static int get_memory(struct platform_device *pdev, struct hdmi *h, struct fb_info *info)
{
	struct device_node *np = of_parse_phandle(pdev->dev.of_node, "memory-region", 0);
	struct resource res;
	int i, ret = np ? of_address_to_resource(np, 0, &res) : -ENODEV;

	of_node_put(np);
	if (ret)
		return ret;
	h->fb_phys = res.start;
	h->fb_size = resource_size(&res) - RUL_BYTES;
	h->rul_phys = res.start + h->fb_size;
	/* Old cache contents must not land on the picture later */
	dma_cache_wback_inv((unsigned long)CKSEG0ADDR(res.start), resource_size(&res));
	h->rul = devm_ioremap(&pdev->dev, h->rul_phys, RUL_BYTES);
	info->screen_buffer = (char *)CKSEG0ADDR(h->fb_phys);	/* below 512 MB: always mapped */
	if (!h->rul)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(windows); i++) {
		windows[i].va = devm_ioremap(&pdev->dev, windows[i].start, windows[i].size);
		if (!windows[i].va)
			return -ENOMEM;
	}
	return 0;
}
#else
static int get_memory(struct platform_device *pdev, struct hdmi *h, struct fb_info *info)
{
	int i;

	h->fb_size = 4 << 20;
	info->screen_buffer = (char *)__get_free_pages(GFP_KERNEL | __GFP_ZERO, get_order(h->fb_size));
	h->rul = (u32 __iomem *)__get_free_pages(GFP_KERNEL | __GFP_ZERO, get_order(RUL_BYTES));
	if (!h->rul || !info->screen_buffer)
		return -ENOMEM;
	h->fb_phys = __pa(info->screen_buffer);
	h->rul_phys = __pa(h->rul);
	for (i = 0; i < ARRAY_SIZE(windows); i++) {
		windows[i].va = (void __iomem *)kzalloc(windows[i].size, GFP_KERNEL);
		if (!windows[i].va)
			return -ENOMEM;
	}
	__raw_writel(0x72410010, windows[0].va);
	return 0;
}
#endif

static int hdmi_probe(struct platform_device *pdev)
{
	struct fb_info *info = framebuffer_alloc(sizeof(struct hdmi), &pdev->dev);
	struct hdmi *h;
	int ret;

	if (!info)
		return -ENOMEM;
	h = info->par;
	h->dev = &pdev->dev;
	mutex_init(&h->lock);
	ret = get_memory(pdev, h, info);
	if (ret)
		goto fail;
	if (rd_safe(CHIP_ID, &h->st.chip))
		dev_warn(h->dev, "cannot read the chip id\n");

	memset(info->screen_buffer, 0, h->fb_size);
	dma_cache_wback_inv((unsigned long)info->screen_buffer, h->fb_size);
	info->flags = FBINFO_VIRTFB | FBINFO_HWACCEL_YPAN | FBINFO_READS_FAST;
	info->screen_size = h->fb_size;
	info->fbops = &hdmi_ops;
	info->pseudo_palette = h->palette;
	strscpy(info->fix.id, "hmb-hdmi", sizeof(info->fix.id));
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_TRUECOLOR;
	info->fix.accel = FB_ACCEL_NONE;
	info->fix.ypanstep = 1;
	info->fix.smem_start = h->fb_phys;
	info->fix.smem_len = h->fb_size;
	fill_var(&info->var, false, h->fb_size);
	info->fix.line_length = info->var.xres * 4;
	ret = register_framebuffer(info);
	if (ret)
		goto fail;
	dev_info(h->dev, "chip %08x, fb%d with %u KB at %08x; HDMI is off until asked for\n",
		 h->st.chip, info->node, h->fb_size >> 10, (u32)h->fb_phys);
	return 0;
fail:
	framebuffer_release(info);
	return dev_err_probe(&pdev->dev, ret, "HDMI driver not started\n");
}

static const struct of_device_id hdmi_match[] = { { .compatible = "arcadyan,hmb2260-hdmi" }, { } };

static struct platform_driver hdmi_driver = {
	.probe	= hdmi_probe,
	.driver	= {
		.name = "hmb-hdmi",
		.of_match_table = hdmi_match,
		.suppress_bind_attrs = true,
	},
};

static int __init hdmi_init(void)
{
	int ret = platform_driver_register(&hdmi_driver);

#ifdef CONFIG_HMB_HDMI_MOCK
	if (!ret)
		ret = PTR_ERR_OR_ZERO(platform_device_register_simple("hmb-hdmi", -1, NULL, 0));
#endif
	return ret;
}
device_initcall(hdmi_init);
