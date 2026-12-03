; GTA VI (PPSA38500 v01.002.001) Mandy / Vicky replaces Lucia 1.1: loaded saves (issue #110).
; Build: nasm -f bin -o swapstream_mandy.bin swapstream.asm
;        nasm -f bin -DVICKY -o swapstream_vicky.bin swapstream.asm
;        (bytes go to RVA CAVE; XML address = RVA + 0x400000)
;
; Why: on a loaded save the game scripts dress the player in the saved look (Lucia's head, hair, body and clothes,
; one item set) 0.5..4 s after the swapped ped is created, over the replacement's own look. Cave 2 (0x8F69B80, run
; from native 0x6C7C270 about 45 times a second) dresses the ped in the replacement's default outfit (Mandy
; 0x8241E9C0 / Vicky 0xEFF6B078, which brings back her head and body sets too) only when (1) an item's set is one of
; the replacement's outfits or 0x42DE0674, and (2) the outfit and the base set 0xDE172CC1 are resident and no
; appearance instance still has the outfit pending. Console probes (2026-12-01): an autosave's look came with set
; 0x42DE0674 and was replaced; a manual save's look came with sets 0xEF6B60A4 / 0x77FF70B6, never matched (1), and
; Lucia stayed. After a saved look the outfit is also streamed out, so (2) fails and cave 2 never asks for it.
;
; Fix, three jumps into this cave (each over whole instructions of cave 2):
;   0x8F69BA9 on_enter  (mov r12,[0xDCDBCB0], 7 bytes): a new player ped opens a window of WINDOW cave 2 runs
;                       (~20 s); every run counts it down.
;   0x8F69E8E classify  (test eax,eax / je / cmp eax,r15d, 7 bytes; cave 2's "is this item's set foreign" helper,
;                       ZF=1 = foreign): inside the window every set but 0 and the default outfit is foreign, so any
;                       look without the default outfit is replaced (cave 2 already leaves a ped that wears the
;                       default outfit alone). Outside the window cave 2's own rule is kept (No clothing works).
;   0x8F69D5C not_ready (lea rdi,[0xB0F8B50], 7 bytes; cave 2's exit when (2) fails): unlock as the original, then on
;                       every 64th pass (the first one included, ~1.4 s) request the outfit stream the way No
;                       clothing's re-dress does (0x8F6A08F): 0x2D509D0(model name hash, &id) and, if the model is
;                       known, 0x1908520(.., asset, 6, 1, 1, &out) under the native's mutex 0xE6B6F10 (recursive: the
;                       native already holds it). No clothing's re-dress made (2) pass in the probe run.
; State (bss tail, zero at start; VI-Patch uses 0xE7C7D00.., Freecam 0xE7C7E00..7F, 120 Hz ..EB7):
;   u32 0xE7C7EC0 not-ready passes, u64 0xE7C7EC8 last player ped, u32 0xE7C7ED0 window runs left.
; No data in the cave (execute-only pages): constants are immediates.

bits 64
%ifndef CAVE
%define CAVE 0x8F6AC00
%endif
org CAVE
%define RVA(x) ($$ + (x) - CAVE)

%ifdef VICKY
%define MODEL 0x63073D1EE4A0783A        ; cs_vicki name hash (cave 1)
%define ASSET 0xC9754ACF                ; outfit stream asset (No clothing, Vicky)
%else
%define MODEL 0x95460BFDB3907738        ; Mandy name hash (cave 1)
%define ASSET 0xEFE7506B                ; outfit stream asset (No clothing, Mandy)
%endif
%define TICK   0xE7C7EC0
%define LASTPED 0xE7C7EC8
%define LEFT   0xE7C7ED0
%define EVERY  64
%define WINDOW 900                      ; cave 2 runs (~45 a second)

; ---- +0x00, from 0x8F69D5C, inside cave 2: rsp = 0 mod 16, the native's mutex and cave 2's 0xB0F8B50 held;
; callee-saved registers are cave 2's and are left alone.
not_ready:
        lea     rdi, [rel RVA(0xB0F8B50)]
        call    RVA(0x1000)                     ; unlock 0xB0F8B50 (the replaced instruction + the call after it)
        mov     eax, [rel RVA(TICK)]
        inc     dword [rel RVA(TICK)]
        test    eax, EVERY - 1
        jnz     .out
        call    request
.out:   jmp     RVA(0x8F69E6C)                  ; cave 2's exit, as before

; request the outfit stream (same calls and arguments as No clothing's re-dress 0x8F6A08F)
request:
        sub     rsp, 0x48                       ; 0x40 of locals, rsp = 0 mod 16 at the calls
        xor     eax, eax
        mov     [rsp], rax
        mov     [rsp + 0x08], rax
        mov     [rsp + 0x10], rax
        mov     [rsp + 0x18], rax
        mov     [rsp + 0x20], rax
        mov     [rsp + 0x28], rax
        mov     [rsp + 0x30], rax
        mov     [rsp + 0x38], rax
        mov     rdi, MODEL
        lea     rsi, [rsp + 0x18]
        xor     edx, edx
        call    RVA(0x2D509D0)
        test    rax, rax
        jz      .done
        lea     rdi, [rel RVA(0xE6B6F10)]
        call    RVA(0x1050)                     ; lock
        lea     rax, [rsp + 0x20]
        push    rax                             ; arg 8
        push    1                               ; arg 7
        lea     rdi, [rsp + 0x10]
        lea     rsi, [rsp + 0x28]
        lea     rdx, [rsp + 0x18]
        mov     ecx, ASSET
        mov     r8d, 6
        mov     r9d, 1
        call    RVA(0x1908520)
        add     rsp, 0x10
        lea     rdi, [rel RVA(0xE6B6F10)]
        call    RVA(0x1000)                     ; unlock
.done:  add     rsp, 0x48
        ret

        times 0xC0 - ($ - $$) db 0xCC
; ---- +0xC0, from 0x8F69BA9 (after cave 2's lock call: rax rcx rdx rsi rdi r8-r11 and flags are free; test r12,r12
; follows)
on_enter:
        mov     r12, [rel RVA(0xDCDBCB0)]       ; the replaced instruction: player ped
        cmp     r12, [rel RVA(LASTPED)]
        je      .same
        mov     [rel RVA(LASTPED)], r12         ; new player ped (a load, a character switch): open the window
        mov     dword [rel RVA(LEFT)], WINDOW
        jmp     RVA(0x8F69BB0)
.same:  cmp     dword [rel RVA(LEFT)], 0
        je      .back
        dec     dword [rel RVA(LEFT)]
.back:  jmp     RVA(0x8F69BB0)

        times 0x100 - ($ - $$) db 0xCC
; ---- +0x100, from 0x8F69E8E: cave 2's helper (called; eax = an item's set, r15d = default outfit; may change ecx,
; edx and flags; ZF=1 = foreign). Every other register is the caller's.
classify:
        test    eax, eax
        jz      .ok
        cmp     eax, r15d
        je      .ok
        cmp     dword [rel RVA(LEFT)], 0
        je      RVA(0x8F69E97)                  ; outside the window: cave 2's own rule (0x42DE0674 / own outfits)
        cmp     eax, eax                        ; inside: foreign (ZF=1)
        ret
.ok:    jmp     RVA(0x8F69EB6)                  ; or ecx,1 / ret (ZF=0)
