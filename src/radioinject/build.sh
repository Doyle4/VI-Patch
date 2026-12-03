#!/bin/bash
# ri.c -> ri.bin (radio inject code that runs in the game, own memory block 0xE802800; station bitmap 0xE802C00) -> ../ri_cave.h
set -e
cd "$(dirname "$0")"
gcc -Os -ffreestanding -fpie -fvisibility=hidden -mno-red-zone -fno-asynchronous-unwind-tables -fno-stack-protector -fno-builtin -fno-math-errno -fno-jump-tables -fno-tree-vectorize -mno-avx -fcf-protection=none -c ri.c -o ri.o
ld -T link.ld -o ri.elf ri.o
objcopy -O binary -j .text ri.elf ri.bin
python3 -c "b=open('ri.bin','rb').read(); open('../ri_cave.h','w').write('#define RI_CAVE_LEN %d\nstatic const char RI_CAVE_HEX[] = \"%s\";\n' % (len(b), b.hex()))"
