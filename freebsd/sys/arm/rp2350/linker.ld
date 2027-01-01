/* FreeBSD/RP2350 kernel image layout (XIP flash + SRAM data/bss/stack). */
ENTRY(reset)
MEMORY {
	FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 4M
	RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 0x7f000
}

SECTIONS {
	__vector_table = ORIGIN(FLASH);
	.text : {
		KEEP(*(.vectors))
		*(.text .text.*)
		*(.rodata .rodata.*)
		KEEP(*(.userland))
		. = ALIGN(32);
		__mpu_tramp_start = .;
		KEEP(*(.mpu_tramp))
		. = ALIGN(32);
		__mpu_tramp_end = .;
		. = ALIGN(4);
		__start_set_sysinit_set = .;
		KEEP(*(set_sysinit_set))
		__stop_set_sysinit_set = .;
		__start_set_sysuninit_set = .;
		KEEP(*(set_sysuninit_set))
		__stop_set_sysuninit_set = .;
		__start_set_sysctl_set = .;
		KEEP(*(set_sysctl_set))
		__stop_set_sysctl_set = .;
		__start_set_pcpu = .;
		KEEP(*(set_pcpu))
		__stop_set_pcpu = .;
		__start_set_sched_instance_set = .;
		KEEP(*(set_sched_instance_set))
		__stop_set_sched_instance_set = .;
		. = ALIGN(4);
	} > FLASH

	.data : {
		__data_start = .;
		*(.data .data.*)
		. = ALIGN(4);
		__data_end = .;
	} > RAM AT > FLASH
	__data_load_start = LOADADDR(.data);

	.bss (NOLOAD) : {
		__bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > RAM

	/DISCARD/ : {
		*(.comment)
		*(.ARM.attributes)
		*(.eh_frame .eh_frame.*)
		*(.note .note.*)
	}
}

__stack_top = ORIGIN(RAM) + LENGTH(RAM);
__stack_bottom = __stack_top - 0x4000;
ASSERT(__bss_end <= __stack_bottom, "RP2350 SRAM overflow")
ASSERT(__bss_end <= 0x20078000, "RP2350 SRAM overflow into userland")
