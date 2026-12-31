/* Flat in-place Thumb userland loaded at 0x20060000. */
ENTRY(_start)
SECTIONS {
	. = 0x20060000;
	.text : {
		KEEP(*(.text.start))
		*(.text .text.*)
		*(.rodata .rodata.*)
	}
	.data : { *(.data .data.*) }
	.bss : { *(.bss .bss.*) *(COMMON) }
	/DISCARD/ : { *(.ARM.exidx) *(.ARM.attributes) *(.comment) }
}
