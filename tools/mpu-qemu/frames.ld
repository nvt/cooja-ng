ENTRY(start)
/* -Wl,--defsym for another memory map */
FLASH_START = DEFINED(FLASH_START) ? FLASH_START : 0;
RAM_START = DEFINED(RAM_START) ? RAM_START : 0x20000000;
MEMORY
{
  FLASH (rx) : ORIGIN = FLASH_START, LENGTH = 256K
  RAM (rwx)  : ORIGIN = RAM_START, LENGTH = 24K
}
SECTIONS
{
  .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > FLASH
  .data : { *(.data*) } > RAM AT > FLASH
  .bss (NOLOAD) : { bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); bss_end = .; } > RAM
  stack_top = ORIGIN(RAM) + LENGTH(RAM);
}
ASSERT(SIZEOF(.data) == 0, "initialised variables are not copied")
