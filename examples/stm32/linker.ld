/* STM32F100RB: 128 KiB of flash, 8 KiB of RAM. */
ENTRY(_entry)
MEMORY
{
    FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 128K
    RAM (rwx)  : ORIGIN = 0x20000000, LENGTH = 8K
}
_stack_top = ORIGIN(RAM) + LENGTH(RAM);
_entry = 0x08000000;
SECTIONS
{
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(4); } > FLASH
    .ARM.exidx : { *(.ARM.exidx*) . = ALIGN(4); } > FLASH
    .data : { _data_start = .; *(.data*) . = ALIGN(4); _data_end = .; } > RAM AT > FLASH
    _data_load = LOADADDR(.data);
    .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
    /* The stack grows down from the end of RAM; keep 2 KiB for it. */
    ASSERT(_bss_end + 2K <= _stack_top, "not enough RAM left for the stack")
}
