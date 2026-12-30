OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS
{
	. = 0x81000000;
	.text : { *(.start) *(.text*) *(.rodata*) *(.data*) *(.sdata*) }
	. = ALIGN(16);
	__bss_start = .;
	.bss : { *(.sbss*) *(.bss*) *(COMMON) }
	. = ALIGN(16);
	_end = .;
	/DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.gnu.attributes) *(.comment) *(.pdr) *(.note*) }
}
