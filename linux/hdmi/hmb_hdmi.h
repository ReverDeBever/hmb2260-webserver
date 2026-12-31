/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* Control interface of the HMB2260 HDMI test driver, on /dev/fb0. */
#ifndef HMB_HDMI_H
#define HMB_HDMI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define HMB_HDMI_720P		0
#define HMB_HDMI_1080P		1

struct hmb_hdmi_status {
	__u32 running;
	__u32 mode;
	__u32 chip;		/* SUN_TOP_CTRL chip family id */
	__u32 connected;	/* a screen is plugged in */
	__u32 failed;		/* address of the first register block without an answer, or 0 */
};

struct hmb_hdmi_reg {
	__u32 addr;		/* physical address */
	__u32 value;
};

#define HMB_HDMI_START		_IO('H', 1)	/* argument: HMB_HDMI_720P or HMB_HDMI_1080P */
#define HMB_HDMI_STOP		_IO('H', 2)
#define HMB_HDMI_STATUS		_IOR('H', 3, struct hmb_hdmi_status)
/* Clock and display registers only; EFAULT when the hardware does not answer */
#define HMB_HDMI_READ		_IOWR('H', 4, struct hmb_hdmi_reg)
#define HMB_HDMI_WRITE		_IOW('H', 5, struct hmb_hdmi_reg)

#endif
