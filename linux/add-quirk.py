"""Add a reduced BCM7241 start-up routine to arch/mips/bmips/setup.c.

It is the port's bcm7429 routine without the USB and SATA parts, and it prints
a marker before each step so a hang can be located over serial.
"""
import sys

path = sys.argv[1]
src = open(path).read()
if "bcm7241_quirks" in src:
    sys.exit(0)

func = r'''
static void __init bcm7241_mark(char c)
{
	void __iomem *uart = (void __iomem *)CKSEG1ADDR(0x10406700);
	int n = 1000000;

	while (!(__raw_readl(uart + 0x14) & 0x20) && --n)
		;
	__raw_writel(c, uart);
}

static void bcm7241_quirks(void)
{
	void __iomem *upg_irq0 = (void __iomem *)CKSEG1ADDR(0x10406680);
	void __iomem *clkgen   = (void __iomem *)CKSEG1ADDR(0x10420000);
	void __iomem *rdc      = (void __iomem *)CKSEG1ADDR(0x10602000);
	void __iomem *rul_nop  = (void __iomem *)CKSEG1ADDR(0x093f0800);
	int d;

	/* Stop display DMA descriptors that CFE may have left active */
	bcm7241_mark('1');
	for (d = 0; d < 8; d++)
		__raw_writel(0, rul_nop + d * 4);
	for (d = 0; d < 32; d++) {
		u32 off = 0x200 + d * 0x10;

		if (__raw_readl(rdc + off + 4) & 0x80000000U) {
			__raw_writel(0x093f0800U, rdc + off + 0);
			__raw_writel(0x80fb0000U, rdc + off + 4);
			__raw_writel(0x00000001U, rdc + off + 8);
			udelay(50);
		}
		__raw_writel(0x687f0000U, rdc + off + 4);
		__raw_writel(0x00000000U, rdc + off + 0);
	}

	/* Forward UART interrupts */
	bcm7241_mark('2');
	__raw_writel(__raw_readl(upg_irq0) | 0x70000, upg_irq0);

	/* Ungate network PLL and GENET0 clocks */
	bcm7241_mark('3');
	__raw_writel(__raw_readl(clkgen + 0x2d8) & ~0x1f, clkgen + 0x2d8);
	__raw_writel(__raw_readl(clkgen + 0x514) & ~0x01, clkgen + 0x514);
	__raw_writel(__raw_readl(clkgen + 0x2e4) | 0x1ff, clkgen + 0x2e4);
	__raw_writel(__raw_readl(clkgen + 0x2ec) | 0x01,  clkgen + 0x2ec);
	__raw_writel(__raw_readl(clkgen + 0x2e0) | 0x01,  clkgen + 0x2e0);
	bcm7241_mark('4');
	bcm7241_mark('\n');
}

'''.replace("static void __init bcm7241_mark", "static void bcm7241_mark")

anchor = "static const struct bmips_quirk bmips_quirk_list[] = {\n"
entry = '\t{ "brcm,bcm7429",\t\t&bcm7429_quirks\t\t\t},\n'
assert src.count(anchor) == 1 and src.count(entry) == 1
src = src.replace(anchor, func.lstrip("\n") + anchor)
src = src.replace(entry, entry + '\t{ "brcm,bcm7241",\t\t&bcm7241_quirks\t\t\t},\n')
open(path, "w").write(src)
