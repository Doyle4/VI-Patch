RIST = 0xE7C6E00;
AUDG = 0xE7BB860;
OUTG = 0xDD42B98;
GENF = 0x6049F0;
ENTRY(ri_gen)
SECTIONS {
  /* free: 0x8F6B9A0..0x8F6BBFF (old FrameGen 3b test area, after owntab/names code which ends <= 0x8F6B9A0) */
  . = 0x8F6B9A0;
  .text : { *(.text*) }
  ASSERT(. <= 0x8F6BC00, "radio inject cave too big (0x8F6BC00 = gyro text2)")
  . = 0xE7C6E80;
  .rodata : { *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.rodata) == 0, "no constants in memory: code pages are execute-only")
  /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
