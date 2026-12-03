PAD0   = 0xE063630;
GSTATE = 0xE800900;   /* payload own memory block (OWN_RVA 0xE800000, vipatch.c) */
RADIO  = 0xDCEC6C0;
FCST   = 0xE7C7E00;
BACK   = 0x8412409;
CAMF   = 0xD826970;
RING   = 0xE7C6D80;
GPDIR  = 0xADB8A30;
VT_TP  = 0xA2DF1D8;
VT_FP  = 0xA2DEF70;
ENTRY(gyro_entry)
SECTIONS {
  /* the payload's own memory block (src/caves.map zone "own"), not the eboot caves */
  . = 0xE800000;
  .text : { stub.o(.text) *(.text) }
  ASSERT(. <= 0xE800600, "gyro text too big (0xE800600 = .text2)")
  . = 0xE800600;
  .text2 : { *(.text2) }
  ASSERT(. <= 0xE800800, "gyro text2 too big (0xE800800 = constants)")
  . = 0xE800800;
  .rodata : { *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  ASSERT(. <= 0xE800900, "gyro constants too big (0xE800900 = GSTATE)")
  /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
