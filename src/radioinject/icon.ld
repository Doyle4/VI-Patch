IC      = 0xE7C6E50;
NAMES   = 0x8F6B880;
FACTORY = 0x8EE1900;
GETTEX  = 0x8EF1290;
ENTRY(icon_hook)
SECTIONS {
  /* free: 0x8F6AE70..0x8F6AFDF (0x8F6AFE0 = the 20-byte "no song line" cave) */
  . = 0x8F6AE70;
  .text : { *(.text.0hook) *(.text*) }
  ASSERT(. <= 0x8F6AFE0, "icon hook too big")
  . = 0xE7C6E80;
  .rodata : { *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.rodata) == 0, "no constants in memory")
  /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
