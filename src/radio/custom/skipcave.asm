; VI-Patch Custom silent (auto v3, 2026-12-01): skip the per-station update for the Custom clone.
; Site 0x669FC2A in the station loop (for every obj+0x40 entry): `mov rdi, r15 ; call 0x6D8E80` (8 bytes,
; orig 4c 89 ff e8 4e 92 03 fa), back to 0x669FC32. rax/rdi are clobbered by the call anyway (next instruction
; reloads rax). While ON != 0 and the station is the clone (eboot bss 0xE7C6000), the update is not called:
; the clone builds / feeds no streams. Cave 0x8F6B780 (free 0x8F6B740..0x8F6B87F after offcave). No data in the cave.
BITS 64
%ifndef CAVE
%define CAVE 0x8F6B780
%endif
ORG CAVE
%define B(a) [rel $$ + ((a) - CAVE)]
%define CLONE 0xE7C6000
%define ON    0xE7C6F20   ; u32 1 = skip the clone's update
%define HITS  0xE7C6F24   ; u32 skipped updates
%define UPD   0x6D8E80
%define BACK  0x669FC32

entry:
    mov rdi, r15
    cmp dword B(ON), 0
    je .call
    lea rax, B(CLONE)
    cmp rdi, rax
    jne .call
    inc dword B(HITS)
    jmp BACK
.call:
    call UPD
    jmp BACK
