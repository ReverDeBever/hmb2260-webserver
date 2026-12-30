"""Add our read-only flash driver (flash_ro.c) to the kernel's build files. Safe to run twice."""
import pathlib
import sys

misc = pathlib.Path(sys.argv[1]) / "drivers/misc"
KCONFIG = '''menu "Misc devices"

config HMB_FLASH_RO
	bool "HMB2260 read-only NAND access"

config HMB_FLASH_RO_MOCK
	bool "Imitate the controller (tests only)"
	select HMB_FLASH_RO
'''
MAKEFILE = "obj-$(CONFIG_HMB_FLASH_RO)\t+= flash_ro.o\nobj-$(CONFIG_AD525X_DPOT)"

for name, old, new in (("Kconfig", 'menu "Misc devices"\n', KCONFIG),
                       ("Makefile", "obj-$(CONFIG_AD525X_DPOT)", MAKEFILE)):
    path = misc / name
    text = path.read_text()
    if "HMB_FLASH_RO" not in text:
        assert text.count(old) == 1, f"{path}: unexpected contents"
        path.write_text(text.replace(old, new))
