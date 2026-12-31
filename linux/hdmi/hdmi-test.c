/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hdmi-test: start the HMB2260's HDMI output and draw test patterns.
 * Uses only /dev/fb0. All messages go to the terminal it was started from (serial).
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "hmb_hdmi.h"

static int fd;
static struct fb_var_screeninfo var;
static struct fb_fix_screeninfo fix;
static uint8_t *mem;

static int fail(const char *what)
{
	fprintf(stderr, "hdmi-test: %s: %s\n", what, strerror(errno));
	return 1;
}

static int geometry(void)
{
	return ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix);
}

/* Text or picture: in KD_GRAPHICS the kernel's text console keeps off the screen */
static void screen_for(int mode)
{
	int tty = open("/dev/tty1", O_RDWR | O_NOCTTY);

	if (tty < 0 || ioctl(tty, KDSETMODE, mode))
		fprintf(stderr, "hdmi-test: /dev/tty1: %s\n", strerror(errno));
	if (tty >= 0)
		close(tty);
}

static uint8_t *first_line(void)
{
	return mem + var.yoffset * fix.line_length;
}

/* ---- Test patterns ------------------------------------------------------- */

static const uint32_t BARS[8] = {
	0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000,
};

static uint32_t bars(int x, int y, int w, int h)
{
	(void)y; (void)h;
	return BARS[x * 8 / w];
}

static uint32_t rgb(int x, int y, int w, int h)
{
	(void)y; (void)h;
	return 0xff0000 >> x * 3 / w * 8;
}

/* From top to bottom: red, green, blue and grey, each from dark to light */
static uint32_t gradient(int x, int y, int w, int h)
{
	uint32_t v = x * 255 / (w - 1);

	switch (y * 4 / h) {
	case 0: return v << 16;
	case 1: return v << 8;
	case 2: return v;
	default: return v * 0x010101;
	}
}

/* White edge, grid of 80 pixels, circle, square and cross: shows cropping and stretching */
static uint32_t shapes(int x, int y, int w, int h)
{
	int dx = x - w / 2, dy = y - h / 2, r = dx * dx + dy * dy, R = h * 3 / 8;

	if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2)
		return 0xffffff;
	if (abs(dx) < 2 || abs(dy) < 2)
		return 0xff0000;
	if (r <= R * R && r >= (R - 6) * (R - 6))
		return 0xffff00;
	if (abs(dx) < h / 8 && abs(dy) < h / 8)
		return 0x00c000;
	return x % 80 == 0 || y % 80 == 0 ? 0x606060 : 0x000040;
}

static uint32_t plain;
static uint32_t solid(int x, int y, int w, int h)
{
	(void)x; (void)y; (void)w; (void)h;
	return plain;
}

static const struct { const char *name; uint32_t (*draw)(int, int, int, int); uint32_t color; } PATTERNS[] = {
	{ "bars", bars, 0 }, { "rgb", rgb, 0 }, { "gradient", gradient, 0 }, { "shapes", shapes, 0 },
	{ "red", solid, 0xff0000 }, { "green", solid, 0x00ff00 }, { "blue", solid, 0x0000ff },
	{ "white", solid, 0xffffff }, { "grey", solid, 0x808080 }, { "black", solid, 0x000000 },
};
#define COUNT ((int)(sizeof(PATTERNS) / sizeof(*PATTERNS)))

static uint32_t sum;	/* of the pixels as they should be */

static int pattern(const char *name)
{
	int i, x, y;

	for (i = 0; i < COUNT && strcmp(PATTERNS[i].name, name); i++)
		;
	if (i == COUNT)
		return -1;
	plain = PATTERNS[i].color;
	sum = 0;
	for (y = 0; y < (int)var.yres; y++) {
		volatile uint32_t *line = (volatile uint32_t *)(first_line() + y * fix.line_length);

		for (x = 0; x < (int)var.xres; x++) {
			uint32_t c = PATTERNS[i].draw(x, y, var.xres, var.yres);

			line[x] = c;
			sum = sum * 31 + c;
		}
	}
	return 0;
}

/* Read the picture memory back: finds damage by anything else that uses it */
static int intact(void)
{
	uint32_t s = 0;
	unsigned int x, y;

	for (y = 0; y < var.yres; y++) {
		volatile uint32_t *line = (volatile uint32_t *)(first_line() + y * fix.line_length);

		for (x = 0; x < var.xres; x++)
			s = s * 31 + line[x];
	}
	return s == sum;
}

/* ---- Registers ----------------------------------------------------------- */

static int peek(uint32_t addr, uint32_t *val)
{
	struct hmb_hdmi_reg r = { addr, 0 };

	if (ioctl(fd, HMB_HDMI_READ, &r))
		return -1;
	*val = r.value;
	return 0;
}

static int dump(uint32_t addr, int count)
{
	uint32_t v;
	int i;

	for (i = 0; i < count; i++, addr += 4) {
		if (i % 4 == 0)
			printf("%s%08x:", i ? "\n" : "", addr);
		if (!peek(addr, &v))
			printf(" %08x", v);
		else if (errno == EFAULT)
			printf(" --------");
		else
			return printf("\n"), fail("register");
	}
	printf("\n");
	return 0;
}

/* List registers that change by themselves, or because of something you do meanwhile */
static int changes(uint32_t addr, int count, int seconds)
{
	uint32_t *old = calloc(count, 4), v;
	int *hits = calloc(count, sizeof(int)), i;
	time_t end = time(NULL) + seconds;

	if (!old || !hits)
		return fail("memory");
	for (i = 0; i < count; i++)
		if (peek(addr + i * 4, &old[i]))
			hits[i] = -1;
	printf("Watching %d registers for %d seconds\n", count, seconds);
	while (time(NULL) < end)
		for (i = 0; i < count; i++)
			if (hits[i] >= 0 && !peek(addr + i * 4, &v) && v != old[i]) {
				if (++hits[i] <= 6)
					printf("%08x: %08x -> %08x\n", addr + i * 4, old[i], v);
				old[i] = v;
			}
	for (i = 0; i < count; i++)
		if (hits[i] > 6)
			printf("%08x: %d changes seen, now %08x\n", addr + i * 4, hits[i], old[i]);
	return 0;
}

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static int ascending(const void *a, const void *b)
{
	return (*(const double *)a > *(const double *)b) - (*(const double *)a < *(const double *)b);
}

/*
 * Pictures per second, measured at the transmitter: bit 26 drops during every vertical sync.
 * A sync is missed when another program has the processor, so gaps count as several pictures.
 */
static double refresh(void)
{
	double gap[120], sorted[120], last = 0, begin = now(), t, total = 0, pictures = 0;
	int n = 0, was = 0, is, i;
	uint32_t v;

	while (n < 120 && (t = now()) < (last ? begin + 5 : begin + 0.3)) {
		if (peek(0x106a0928, &v))
			return 0;
		is = v >> 26 & 1;
		if (was && !is) {
			if (last)
				gap[n++] = t - last;
			last = t;
		}
		was = is;
	}
	if (n < 10)
		return 0;
	memcpy(sorted, gap, sizeof(gap));
	qsort(sorted, n, sizeof(*sorted), ascending);
	for (i = 0; i < n; i++) {
		total += gap[i];
		pictures += (int)(gap[i] / sorted[n / 2] + 0.5);
	}
	return pictures / total;
}

/* ---- Commands ------------------------------------------------------------ */

static int info(void)
{
	struct hmb_hdmi_status s;
	double hz;

	if (ioctl(fd, HMB_HDMI_STATUS, &s) || geometry())
		return fail("status");
	printf("chip            %08x\n", s.chip);
	printf("HDMI output     %s\n", s.running ? "on" : "off");
	printf("screen          %s\n", s.connected ? "connected" : "not connected");
	if (s.failed)
		printf("no answer from  %08x\n", s.failed);
	printf("mode            %s\n", s.mode ? "1080p" : "720p");
	printf("picture         %ux%u, %u bits per pixel, %u bytes per line\n",
	       var.xres, var.yres, var.bits_per_pixel, fix.line_length);
	printf("pixel format    XRGB8888 (red bit %u, green %u, blue %u)\n",
	       var.red.offset, var.green.offset, var.blue.offset);
	printf("picture memory  %08lx, %u KB\n", fix.smem_start, fix.smem_len / 1024);
	printf("shown from line %u of %u\n", var.yoffset, var.yres_virtual);
	hz = refresh();
	if (hz)
		printf("refresh         %.2f Hz, measured at the transmitter\n", hz);
	else
		printf("refresh         no signal measured\n");
	return 0;
}

static int set_mode(const char *mode)
{
	int full = mode && !strcmp(mode, "1080p");

	if (mode && !full && strcmp(mode, "720p"))
		return fprintf(stderr, "hdmi-test: mode is 720p or 1080p\n"), 1;
	if (geometry())
		return fail("geometry");
	var.xres = full ? 1920 : 1280;
	var.yres = full ? 1080 : 720;
	var.yoffset = 0;
	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	return ioctl(fd, FBIOPUT_VSCREENINFO, &var) ? fail("mode") : 0;
}

static int power_on(void)
{
	return ioctl(fd, HMB_HDMI_START) ? fail("start (see the messages above, or dmesg)") : 0;
}

static int start(const char *mode)
{
	screen_for(KD_GRAPHICS);
	ioctl(fd, HMB_HDMI_STOP);
	return set_mode(mode) || power_on();
}

/* Back to the text console; starts the output if it is off */
static int terminal(const char *mode)
{
	struct hmb_hdmi_status s;

	if (ioctl(fd, HMB_HDMI_STATUS, &s))
		return fail("status");
	screen_for(KD_TEXT);
	if (set_mode(mode ? mode : s.running && s.mode == HMB_HDMI_720P ? "720p" : "1080p"))
		return 1;
	return s.running ? 0 : power_on();
}

static int draw(const char *name)
{
	double begin;

	if (geometry())
		return fail("geometry");
	mem = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (mem == MAP_FAILED)
		return fail("mmap");
	screen_for(KD_GRAPHICS);
	begin = now();
	if (pattern(name))
		return fprintf(stderr, "hdmi-test: unknown pattern '%s'\n", name), 1;
	begin = now() - begin;
	if (!intact())
		return fprintf(stderr, "hdmi-test: picture memory reads back wrong\n"), 1;
	printf("Pattern '%s' is in picture memory (%.0f ms), read back correctly\n", name, begin * 1000);
	return 0;
}

static int usage(void)
{
	int i;

	printf("hdmi-test run [720p|1080p]                 start the output and draw colour bars\n"
	       "hdmi-test start [720p|1080p]               only start\n"
	       "hdmi-test draw <pattern>                  ");
	for (i = 0; i < COUNT; i++)
		printf(" %s", PATTERNS[i].name);
	printf("\n"
	       "hdmi-test terminal [720p|1080p]            back to the command line on the screen\n"
	       "hdmi-test hold <seconds>                   keep checking the picture memory\n"
	       "hdmi-test info | stop\n"
	       "hdmi-test read <address> [count]           show clock or display registers\n"
	       "hdmi-test write <address> <value>\n"
	       "hdmi-test watch <address> <count> [sec]    show which registers change\n");
	return 1;
}

int main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "", *a = argc > 2 ? argv[2] : NULL, *b = argc > 3 ? argv[3] : NULL;

	setvbuf(stdout, NULL, _IOLBF, 0);
	fd = open("/dev/fb0", O_RDWR);
	if (fd < 0)
		return fail("/dev/fb0");
	if (!strcmp(cmd, "info"))
		return info();
	if (!strcmp(cmd, "start"))
		return start(a);
	if (!strcmp(cmd, "run"))
		return start(a) || draw("bars") || info();
	if (!strcmp(cmd, "terminal"))
		return terminal(a);
	if (!strcmp(cmd, "draw") && a)
		return draw(a);
	if (!strcmp(cmd, "stop"))
		return ioctl(fd, HMB_HDMI_STOP) ? fail("stop") : 0;
	if (!strcmp(cmd, "hold") && a) {
		double begin = now();

		if (draw("shapes"))
			return 1;
		for (; now() < begin + atoi(a); sleep(1))
			if (!intact())
				return printf("Picture memory changed after %.0f s\n", now() - begin), 1;
		return printf("Picture memory unchanged for %.0f s\n", now() - begin), 0;
	}
	if (!strcmp(cmd, "read") && a)
		return dump(strtoul(a, NULL, 16), b ? atoi(b) : 1);
	if (!strcmp(cmd, "write") && a && b) {
		struct hmb_hdmi_reg r = { strtoul(a, NULL, 16), strtoul(b, NULL, 16) };

		return ioctl(fd, HMB_HDMI_WRITE, &r) ? fail("write") : dump(r.addr, 1);
	}
	if (!strcmp(cmd, "watch") && a && b)
		return changes(strtoul(a, NULL, 16), atoi(b), argc > 4 ? atoi(argv[4]) : 10);
	return usage();
}
