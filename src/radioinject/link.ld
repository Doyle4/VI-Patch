RIST = 0xE7C6E00;
AUDG = 0xE7BB860;
OUTG = 0xDD42B98;
GENF = 0x6049F0;
RIBM = 0xE802C00;
ENTRY(ri_gen)
SECTIONS {
  /* own memory block 0xE802800..0xE802C00 */
  . = 0xE802800;
  .text : { *(.text*) }
  ASSERT(. <= 0xE802C00, "radio inject cave too big (0xE802C00 = station bitmap)")
  . = 0xE7C6E80;
  .rodata : { *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.rodata) == 0, "no constants in memory: code pages are execute-only")
  /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
