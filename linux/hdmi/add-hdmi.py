"""Add the HDMI test driver to the kernel source. Safe to run twice."""
import pathlib
import shutil
import sys

here = pathlib.Path(__file__).parent
fbdev = pathlib.Path(sys.argv[1]) / "drivers/video/fbdev"
KCONFIG = '''config HMB_HDMI
	bool "HMB2260 HDMI test driver"
	depends on FB
	select FB_SYSMEM_HELPERS

config HMB_HDMI_MOCK
	bool "Imitate the display hardware (tests only)"
	depends on FB
	select HMB_HDMI

'''
ANCHOR = 'source "drivers/video/fbdev/omap/Kconfig"\n'

for name in ("hmb_hdmi.c", "hmb_hdmi.h", "bcm7429_modes.h"):
    if not (fbdev / name).exists() or (fbdev / name).read_bytes() != (here / name).read_bytes():
        shutil.copyfile(here / name, fbdev / name)

text = (fbdev / "Kconfig").read_text()
assert text.count(ANCHOR) == 1
if KCONFIG + ANCHOR not in text:
    before, after = text.split(ANCHOR)
    before = before.split("config HMB_HDMI\n")[0]        # drop an older version of ours
    (fbdev / "Kconfig").write_text(before + KCONFIG + ANCHOR + after)
text = (fbdev / "Makefile").read_text()
if "HMB_HDMI" not in text:
    (fbdev / "Makefile").write_text(text.rstrip("\n") + "\nobj-$(CONFIG_HMB_HDMI)\t\t+= hmb_hdmi.o\n")
