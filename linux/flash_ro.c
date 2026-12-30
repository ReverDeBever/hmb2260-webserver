// SPDX-License-Identifier: GPL-2.0
/*
 * Read-only access to the HMB2260's NAND flash, for making a backup.
 *
 * The only command this driver can send is PAGE_READ. It contains no program or
 * erase command and no write handler, and leaves the settings made by CFE alone.
 * Register layout: Broadcom NAND controller v6.0/6.1 (see brcmnand.c).
 *
 * /dev/flash (char 10,250) is a list of records, one per 2 KB page:
 *   2048 bytes data, 64 bytes spare area, 4 bytes status (little-endian)
 * Status: bit 0-3 = sector unreadable, bit 8-11 = sector had corrected errors.
 */
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/uaccess.h>

#define NAND_PHYS	0x10412800
#define FLASH_BYTES	0x20000000u
#define PAGE_BYTES	2048
#define OOB_BYTES	64
#define REC_BYTES	(PAGE_BYTES + OOB_BYTES + 4)
#define PAGES		(FLASH_BYTES / PAGE_BYTES)

enum {
	REVISION = 0x00, CMD_START = 0x04, CMD_EXT_ADDR = 0x08, CMD_ADDR = 0x0c,
	INTFC_STATUS = 0x14, CS_SELECT = 0x18, ACC_CONTROL = 0x50, CONFIG = 0x54,
	UNCORR_COUNT = 0xfc, CORR_EXT_ADDR = 0x10c, CORR_ADDR = 0x110,
	UNCORR_EXT_ADDR = 0x114, UNCORR_ADDR = 0x118, DEVICE_ID = 0x194,
	OOB_READ = 0x200, DATA = 0x400,
};

#define CMD_PAGE_READ	0x01000000u
#define READY		0xf0000000u

static DEFINE_MUTEX(lock);
static u8 rec[REC_BYTES] __aligned(4);

#ifndef CONFIG_HMB_FLASH_RO_MOCK
static void __iomem *base;

static u32 rd(u32 reg)
{
	return __raw_readl(base + reg);
}

static void wr(u32 reg, u32 val)
{
	__raw_writel(val, base + reg);
	__raw_readl(base + reg);
}

static int hw_init(void)
{
	base = ioremap(NAND_PHYS, 0x600);
	return base ? 0 : -ENOMEM;
}
#else
/* Imitation controller for tests: data words are the byte address, inverted for OOB */
static u32 regs[0x600 / 4];

static u32 rd(u32 reg)
{
	return regs[reg / 4];
}

static void wr(u32 reg, u32 val)
{
	int i;

	regs[reg / 4] = val;
	if (reg != CMD_START || val != CMD_PAGE_READ)
		return;
	for (i = 0; i < 128; i++)
		regs[DATA / 4 + i] = regs[CMD_ADDR / 4] + i * 4;
	for (i = 0; i < 4; i++)
		regs[OOB_READ / 4 + i] = ~(regs[CMD_ADDR / 4] + i);
	if (regs[CMD_ADDR / 4] == 0x00200200)
		regs[UNCORR_ADDR / 4] = 0x00200200;
	if (regs[CMD_ADDR / 4] == 0x00200c00)
		regs[CORR_ADDR / 4] = 0x00200c00;
}

static int hw_init(void)
{
	regs[REVISION / 4] = 0x600;
	regs[INTFC_STATUS / 4] = READY;
	return 0;
}
#endif

static int wait_ready(void)
{
	ktime_t end = ktime_add_ms(ktime_get(), 100);

	while ((rd(INTFC_STATUS) & READY) != READY)
		if (ktime_after(ktime_get(), end))
			return (rd(INTFC_STATUS) & READY) == READY ? 0 : -EIO;
	return 0;
}

static int read_page(u32 page)
{
	u32 *data = (u32 *)rec, status = 0;
	u8 *oob = rec + PAGE_BYTES;
	int s, i, ret;

	for (s = 0; s < 4; s++) {
		u32 bad_before = rd(UNCORR_COUNT), word;

		wr(UNCORR_ADDR, 0);
		wr(CORR_ADDR, 0);
		wr(UNCORR_EXT_ADDR, 0);
		wr(CORR_EXT_ADDR, 0);
		wr(CMD_EXT_ADDR, 0);
		wr(CMD_ADDR, page * PAGE_BYTES + s * 512);
		ret = wait_ready();
		if (ret)
			return ret;
		wr(CMD_START, CMD_PAGE_READ);
		ret = wait_ready();
		if (ret)
			return ret;

		for (i = 0; i < 128; i++)
			*data++ = rd(DATA + i * 4);
		for (i = 0; i < 16; i++) {
			if (!(i & 3))
				word = rd(OOB_READ + i);
			*oob++ = word >> (24 - 8 * (i & 3));
		}
		if (rd(UNCORR_ADDR) || rd(UNCORR_COUNT) != bad_before)
			status |= 1 << s;
		else if (rd(CORR_ADDR))
			status |= 0x100 << s;
	}
	*(u32 *)(rec + PAGE_BYTES + OOB_BYTES) = cpu_to_le32(status);
	return 0;
}

static ssize_t flash_read(struct file *f, char __user *buf, size_t len, loff_t *pos)
{
	u32 page = (u32)*pos / REC_BYTES;
	ssize_t done = 0;
	int ret = 0;

	if ((u32)*pos % REC_BYTES)
		return -EINVAL;
	mutex_lock(&lock);
	while (len - done >= REC_BYTES && page < PAGES) {
		ret = read_page(page);
		if (ret) {
			pr_err("flash_ro: page %u failed, status %08x\n", page, rd(INTFC_STATUS));
			break;
		}
		if (copy_to_user(buf + done, rec, REC_BYTES)) {
			ret = -EFAULT;
			break;
		}
		done += REC_BYTES;
		page++;
		cond_resched();
	}
	mutex_unlock(&lock);
	*pos += done;
	return done ? done : ret;
}

static loff_t flash_llseek(struct file *f, loff_t off, int whence)
{
	return fixed_size_llseek(f, off, whence, (loff_t)PAGES * REC_BYTES);
}

static const struct file_operations flash_fops = {
	.owner	= THIS_MODULE,
	.read	= flash_read,
	.llseek	= flash_llseek,
};

static struct miscdevice flash_dev = {
	.minor	= 250,
	.name	= "flash",
	.fops	= &flash_fops,
	.mode	= 0400,
};

static int __init flash_ro_init(void)
{
	int ret = hw_init();
	u32 ver;

	if (ret)
		return ret;
	ver = rd(REVISION) & 0xffff;
	pr_info("flash_ro: controller v%x.%x id %08x select %08x acc %08x config %08x status %08x\n",
		ver >> 8, ver & 255, rd(DEVICE_ID), rd(CS_SELECT), rd(ACC_CONTROL), rd(CONFIG),
		rd(INTFC_STATUS));
	if (ver != 0x600 && ver != 0x601) {
		pr_err("flash_ro: unexpected controller version, not touching it\n");
		return -ENODEV;
	}
	return misc_register(&flash_dev);
}
device_initcall(flash_ro_init);
