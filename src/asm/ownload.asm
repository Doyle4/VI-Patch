; Own memory block loader (vipatch.c own_ensure). One-shot: the payload points the CPad::Update site 0x8412402
; (`cmp dword [rbx+0x5b0],0`, 7 B, the Gyro aim site) here, asks with S_REQ = 1, waits for S_REQ = 2 and puts the
; site back. The game's own pad thread calls libkernel mmap(OWN, SZ, prot, MAP_ANON|MAP_PRIVATE|MAP_FIXED|MAP_EXCL,
; -1, 0): no game thread is stopped or hijacked (ptrace did that and the next save load never finished, console
; 2026-12-02). Every caller-saved register is kept; the original instruction runs last, so the flags are its own.
; No red-zone skip: CPad::Update has just called scePadReadState (not a leaf), and the Gyro aim stub on the same site
; pushes right away too. Must stay <= 128 B (0x8F69400 = Unlock hidden settings).
; nasm -f bin -o ownload.bin ownload.asm
BITS 64
%define CAVE   0x8F69380            ; 128 B gap after First person, outside LPZ Framegen's 0x8F6A600..0x8F6BD31
%define BACK   0x8412409
%define OWN    0xE800000            ; vipatch.c OWN_RVA
%define SZ     0x40000              ; vipatch.c OWN_SZ
%define MFLAGS 0x5012               ; MAP_ANON 0x1000 | MAP_EXCL 0x4000 | MAP_FIXED 0x10 | MAP_PRIVATE 2
%define S_FN   0xE7C5500            ; u64 libkernel mmap (payload)
%define S_REQ  0xE7C5508            ; u32 1 = asked, 3 = running, 2 = done
%define S_PROT 0xE7C550C            ; u32 prot (payload: 7, then 3 + kernel_mprotect if refused)
%define S_RES  0xE7C5510            ; u64 mmap result
org CAVE
%define RVA(x) ($$ + (x) - CAVE)      ; rip-relative to an RVA (as freecam.asm)

        push    rax
        push    rcx
        mov     eax, 1
        mov     ecx, 3
        lock cmpxchg [rel RVA(S_REQ)], ecx           ; 1 -> 3: only one thread, only once
        pop     rcx
        pop     rax
        jne     .skip
        push    rax
        push    rcx
        push    rdx
        push    rsi
        push    rdi
        push    r8
        push    r9
        push    r10
        push    r11
        push    rbp
        mov     rbp, rsp
        and     rsp, -16
        lea     rdi, [rel RVA(OWN)]
        mov     esi, SZ
        mov     edx, [rel RVA(S_PROT)]
        mov     ecx, MFLAGS
        or      r8, -1
        xor     r9d, r9d
        call    [rel RVA(S_FN)]
        mov     [rel RVA(S_RES)], rax
        mov     dword [rel RVA(S_REQ)], 2
        mov     rsp, rbp
        pop     rbp
        pop     r11
        pop     r10
        pop     r9
        pop     r8
        pop     rdi
        pop     rsi
        pop     rdx
        pop     rcx
        pop     rax
.skip:  cmp     dword [rbx+0x5b0], 0            ; the original instruction
        jmp     RVA(BACK)
