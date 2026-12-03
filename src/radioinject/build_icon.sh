#!/bin/bash
# icon.c -> icon.bin at 0x8F6AE70 (one-shot image + texture helper thread, RADIO-INJECT.md sec. 7)
set -e
cd "$(dirname "$0")"
gcc -Os -ffreestanding -fpie -fvisibility=hidden -mno-red-zone -fno-asynchronous-unwind-tables -fno-stack-protector \
    -fno-builtin -fno-math-errno -fno-jump-tables -fno-tree-vectorize -mno-avx -fcf-protection=none -c icon.c -o icon.o
ld -T icon.ld -o icon.elf icon.o
objcopy -O binary -j .text icon.elf icon.bin
ls -l icon.bin
