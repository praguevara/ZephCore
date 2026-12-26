MEMORY { FLASH (rx) : ORIGIN = ZC_BASE, LENGTH = 4K  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 256K }
__stack = 0x20040000;
SECTIONS {
  .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > FLASH
  .data : { *(.data*) } > RAM
  .bss : { *(.bss*) *(COMMON) } > RAM
  ASSERT(SIZEOF(.data) + SIZEOF(.bss) == 0, "no RAM state")
  /DISCARD/ : { *(.ARM.*) *(.comment) }
}
ENTRY(Reset_Handler)
