; VI-Patch 120 Hz v5 (2026-12-01): 120 Hz on every sceVideoOutOpen (HSgod's wrapper behaviour), the payload no
; longer arms the late call (pad_entry stays, unused). v4: sceVideoOutOpen GOT hook (first 120 Hz request) + a one-shot late ConfigureOutput(15) from the game's
; pad read (called every frame), armed by the payload once the game is set up: the system resets the output to 60 Hz
; during startup; a call after that sticks (route of Swordpdf/ps5-mvfg, which calls it at its module bring-up).
; Method (IsOutputSupported / ConfigureOutput, mode 15 = 120 Hz, re-applied after every RegisterBuffers):
; illusionyy / PS Patch System (Apache-2.0). Open-slot route, early freeze, flip-rate constants: HSgod. Own code.
; Entered via the PLT `jmp [GOT]`: rsp = 8 mod 16, the game's arguments untouched.
BITS 64
%ifndef CAVE
%define CAVE 0x8F6BE00
%endif
ORG CAVE
%define B(a) [rel $$ + ((a) - CAVE)]
%define REAL 0xE7C7E80   ; u64 real sceVideoOutOpen
%define ISP  0xE7C7E88   ; u64 sceVideoOutIsOutputSupported
%define CFG  0xE7C7E90   ; u64 sceVideoOutConfigureOutput
%define STAT 0xE7C7E98   ; u32 0 pending, 1 = 120 Hz on, 2 = not supported / failed
%define R1   0xE7C7E9C   ; u32 IsOutputSupported result
%define R2   0xE7C7EA0   ; u32 ConfigureOutput result
%define HND  0xE7C7EA4   ; u32 handle returned by Open
%define RPAD 0xE7C7EA8   ; u64 real pad read function (scePadReadState / scePadRead)
%define ARM  0xE7C7EB0   ; u32 1 = payload asks for one late ConfigureOutput
%define NRE  0xE7C7EB8   ; u32 late calls done
%define RRE  0xE7C7EBC   ; u32 last late ConfigureOutput result
%define NOPEN 0xE7C7EB4  ; u32 sceVideoOutOpen calls seen (v5)

open_entry:                  ; CAVE + 0
    push rbx                 ; rsp = 0 mod 16
    call qword B(REAL)       ; the real sceVideoOutOpen with the game's arguments
    mov ebx, eax
    mov B(HND), eax
    lock inc dword B(NOPEN)
    test eax, eax
    js .ret                  ; Open failed: leave it alone
                             ; v5: every screen open asks for 120 Hz (like HSgod's wrapper), no late call needed
    mov rax, B(ISP)
    test rax, rax
    jz .fail
    mov edi, ebx
    mov esi, 15
    xor edx, edx
    xor ecx, ecx
    xor r8d, r8d
    call rax
    mov B(R1), eax
    test eax, eax
    jle .fail
    mov rax, B(CFG)
    test rax, rax
    jz .fail
    mov edi, ebx
    mov esi, 15
    xor edx, edx
    xor ecx, ecx
    xor r8d, r8d
    call rax
    mov B(R2), eax
    test eax, eax
    jnz .fail
    mov dword B(STAT), 1
    jmp .ret
.fail:
    cmp dword B(STAT), 0
    jne .ret                 ; an earlier open already got 120 Hz: keep that result
    mov dword B(STAT), 2
.ret:
    mov eax, ebx
    pop rbx
    ret

    times 0x90 - ($ - $$) db 0xcc
pad_entry:                   ; CAVE + 0x90: the game's pad read (scePadReadState / scePadRead), every frame
    cmp dword B(ARM), 0
    je .go
    xor eax, eax
    xchg eax, B(ARM)         ; take the request (one thread)
    test eax, eax
    jz .go
    push rdi
    push rsi
    push rdx
    push rcx
    push r8
    push r9
    sub rsp, 8               ; entry rsp = 8 mod 16: 6 pushes + 8 -> 0 mod 16
    mov rax, B(CFG)
    test rax, rax
    jz .out
    mov edi, B(HND)
    mov esi, 15
    xor edx, edx
    xor ecx, ecx
    xor r8d, r8d
    call rax
    mov B(RRE), eax
    lock inc dword B(NRE)
.out:
    add rsp, 8
    pop r9
    pop r8
    pop rcx
    pop rdx
    pop rsi
    pop rdi
.go:
    jmp qword B(RPAD)
