PAD0   = 0xE063630;
GSTATE = 0xE7C6B00;
RADIO  = 0xDCEC6C0;
FCST   = 0xE7C7E00;
BACK   = 0x8412409;
CAMF   = 0xD826970;

GPDIR  = 0xADB8A30;
VT_TP  = 0xA2DF1D8;
VT_FP  = 0xA2DEF70;
ENTRY(gyro_entry)
SECTIONS {
  . = 0x8F6A600;
  .text : { stub.o(.text) *(.text) }
  ASSERT(. <= 0x8F6A940, "gyro XML text too big (caves.map: 0x8F6A940 = free)")
  /* 0x8F6AC00.. = Mandy/Vicky 1.1 swapstream cave (PR #113): the rest of the gyro goes to the 2nd free area */
  . = 0x8F6BC00;
  .text2 : { *(.text2) }
  ASSERT(. <= 0x8F6BDD0, "gyro XML text2 too big (caves.map: 0x8F6BE00 = 120 Hz)")
  /* game code pages are execute-only: every constant goes to free bss (written at install) */
  . = 0xE7C6C00;
  .rodata : { *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.rodata) == 0, "XML build: no constants in memory")
  /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
