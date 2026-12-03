; VI-Patch Custom = Radio Off: one-word request writer on the game's main thread (2026-12-01).
; Site 0x840F896 `mov rdi,[rip+..]` (7 bytes, orig 48 8b 3d b3 54 c5 05, RDIP 0xE064D50) in the pad manager update,
; back to 0x840F89D. Cave 0x8F6B700 (free 0x8F6B700..0x8F6B87F; the beep test used 0x8F6B400..0x8F6B6D7).
; radiocustom (mode "auto") puts the player's vehicle radio emitter in REQP and the request in REQV; the cave writes
; [REQP + 0x200] = REQV once (emitter radio request: 1 = on, 2 = off; the radio update 0xE4339E turns it into
; emitter +0x3D7) and clears REQP. The payload never writes game heap itself. No calls.
BITS 64
%ifndef CAVE
%define CAVE 0x8F6B700
%endif
ORG CAVE
%define B(a) [rel $$ + ((a) - CAVE)]
%define REQP 0xE7C6F00   ; u64 emitter (0 = nothing to do)
%define REQV 0xE7C6F08   ; u32 value for emitter +0x200
%define DONE 0xE7C6F0C   ; u32 requests written
%define CNT  0xE7C6F10   ; u32 frames (alive check)
%define NEXT 0x840F89D
%define RDIP 0xE064D50

entry:
    push rax
    push rcx
    inc dword B(CNT)
    mov rax, B(REQP)
    test rax, rax
    jz .go
    mov ecx, B(REQV)
    mov [rax + 0x200], ecx
    mov qword B(REQP), 0
    inc dword B(DONE)
.go:
    pop rcx
    pop rax
    mov rdi, B(RDIP)
    jmp NEXT
