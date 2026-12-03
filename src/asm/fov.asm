; GTA VI (PPSA38500 v01.002.001) "view cave" v2: FOV in percent (3rd / 1st person separate) + ultrawide letterbox.
; Build: fov\build_fov.py (nasm in WSL, capstone checks). Read FOV.md. v1 (L3 + D-pad slider): fov\slider-v1\.
;
; Every view entry (XML "FOV ...", "Ultrawide N:9 (letterbox)" v0.4, payload group "FOV") writes the SAME cave
; bytes (this cave + fov_fp.asm) and the SAME 4 hook bytes; XML entries add only their OWN data word. So they stack.
;
; Where the FOV value comes from (percent of tan(FOV/2); 100 = game value):
;   S = RVA 0xE7C7F80 (bss tail page, zero at start; Weather 3.3 0xE7C7F00..07, ultrawide v0.3 0xE7C7F40..57)
;     S+0x0 u32 pct   third person, written LIVE by the VI-Patch payload from /data/vi-patch/fov.txt (0 = not set)
;     S+0x8 u32 pct   first person (view-mode controller +0x98 == 2, fov_fp.asm), from fov.txt (0 = not set)
;   D = RVA 0x9EC9F00 (zero tail of the read-only segment, CAS-UPSCALE.md 2.3; XML 0x0A2C9F00), read only:
;     D+0x0  float dK  = K - 1  ultrawide letterbox: tan(fovV/2) *= K   (K = 2160 / band rows)
;     D+0x8  u32  pct  third-person preset of an XML "FOV nnn%" entry (0 = none)
;     D+0x10 u32  pct  first-person preset of an XML "First person FOV nnn%" entry (0 = none)
;   pct = S value if non-zero (payload), else D preset if non-zero, else 100. D+8/D+0x10 sit at the SAME distance
;   from S+0/S+8 (DELTA), so one displacement reads the preset of the current view.
; Result: fov' = 2*atan(tan(fov/2) * (1+dK) * pct/100). At a fixed aspect, scaling tan(fovV/2) scales tan(fovH/2)
; by the same factor: an even "zoom out", proportions kept, nothing stretched. The payload clamps pct to 30..400;
; fpatan keeps fov' < 180 for any value; inputs >= 160 deg are left alone.
;
; Hooks = the ultrawide v0.3 ones (ultrawide\uw_fov.asm, LIVE PROVEN; the slider build of this cave LIVE PROVEN
; 2026-11-28): C1 0xA7A35B viewport FOV, C2 0xA7A44C previous-frame FOV (TAA / motion stays consistent),
; R1 0xA78625 render-slot camera frame FOV, P1 0x196C03C grcViewport::Perspective.
; Filter (Kemerd / VIctory-NVIDIA-RT, GPL-3, crates/victory-gpu/src/aspect.rs projection()): only a 16:9 +-2 %
; perspective is touched. C1/C2/R1 test the display aspect global 0xE7BBB18 (the camera function copied exactly
; this value to [rbp-0xee0] at 0xA7A32C); P1 tests its aspect argument (xmm1).
; No imports; the only call out is isfp (fov_fp.asm). Memory writes: own stack, render-slot FOV (R1, as v0.3).
; No buttons (the L3 + D-pad slider of v1 is removed: the game uses those buttons).
; Licence GPL-3.0 (filter and widen rule derived from VIctory-NVIDIA-RT).

bits 64
%ifndef CAVE
%define CAVE 0x8F6A270
%endif
org CAVE
%define RVA(x) ($$ + (x) - CAVE)

%define G_ASPECT     0xE7BBB18
%define G_DEBUGFLAGS 0xD826A14
%define D_K          0x9EC9F00
%define D_N          0x9EC9F08
%define S_N          0xE7C7F80
%define S_NFP        0xE7C7F88
%define DELTA        (D_N - S_N)    ; S_N -> D_N and S_NFP -> D_NFP (D+0x10)
%define ISFP         0x8F6BFA8      ; fov_fp.asm (second, small cave)

%define RET_C1  0xA7A363
%define RET_C2  0xA7A454
%define RET_R1  0xA7862C
%define RET_P1  0x196C044

; ---- C1: 0xA7A35B  (was vmovss xmm0, [rbp-0xe30])
c1:     call    cfov
        jmp     RVA(RET_C1)

; ---- C2: 0xA7A44C  (was vmovsd xmm0, [rbp-0xe30] = {FOV, near})
c2:     call    cfov
        vpinsrd xmm0, xmm0, [rbp-0xe2c], 1
        jmp     RVA(RET_C2)

; ---- R1: 0xA78625  (was test byte [0xD826A14], 4). rbx = 0xDCC8350, r12 = slot index.
r1:     push    rax
        push    rcx
        push    rdx
        imul    rdx, r12, 0xB0
        add     rdx, rbx
        mov     ecx, [rel RVA(G_ASPECT)]
        mov     eax, [rdx+0x1CC0+0x50]
        call    widen
        mov     [rdx+0x1CC0+0x50], eax
        pop     rdx
        pop     rcx
        pop     rax
        test    byte [rel RVA(G_DEBUGFLAGS)], 4     ; the original instruction (sets the flags)
        jmp     RVA(RET_R1)

; ---- P1: 0x196C03C  (was vmovss [rbx+0x6dc], xmm1) in grcViewport::Perspective(xmm0 fov, xmm1 aspect)
p1:     push    rax
        push    rcx
        vmovd   ecx, xmm1
        vmovd   eax, xmm0
        call    widen
        vmovd   xmm0, eax
        pop     rcx
        pop     rax
        vmovss  [rbx+0x6dc], xmm1
        jmp     RVA(RET_P1)

; ---- cfov: xmm0 := widen([rbp-0xe30]) (upper lanes zero, as the original vmovss). Keeps every GPR.
cfov:   push    rax
        push    rcx
        mov     ecx, [rel RVA(G_ASPECT)]
        mov     eax, [rbp-0xe30]
        call    widen
        vmovd   xmm0, eax
        pop     rcx
        pop     rax
        ret

; ---- widen: eax = FOV bits (degrees, vertical), ecx = aspect bits -> eax. Clobbers ecx and flags only.
widen:  sub     ecx, ASP_LO
        cmp     ecx, ASP_RANGE
        ja      .r                      ; not the 16:9 perspective
        cmp     eax, FOV_MAX
        jae     .r                      ; >= 160, negative, NaN
        push    rax
        lea     rax, [rel RVA(S_N)]
        call    RVA(ISFP)
        jne     .tp
        add     rax, 8                  ; first person: S_NFP (preset D_NFP)
.tp:    mov     ecx, [rax]              ; payload value
        test    ecx, ecx
        jnz     .pc
        mov     ecx, [rax+DELTA]        ; XML preset
        jecxz   .z
.pc:    sub     ecx, 100                ; n = pct - 100
.z:     pop     rax
        test    ecx, ecx
        jnz     .go
        cmp     dword [rel RVA(D_K)], 0
        je      .r                      ; nothing on: the value stays bit-exact
.go:    sub     rsp, 8
        mov     [rsp+4], ecx            ; n
        mov     [rsp], eax
        fld     dword [rsp]
        mov     dword [rsp], PI_360     ; degrees -> half angle in radians
        fmul    dword [rsp]
        fptan                           ; st0 = 1, st1 = t
        fstp    st0
        fld     st0
        fmul    dword [rel RVA(D_K)]
        faddp   st1, st0                ; t * (1 + dK)
        fld     st0
        fimul   dword [rsp+4]
        mov     dword [rsp], STEP       ; 0.01
        fmul    dword [rsp]
        faddp   st1, st0                ; * (1 + n/100) = * pct/100
        fld1
        fpatan                          ; atan(t'), always < 90 deg
        mov     dword [rsp], R360_PI    ; half angle in radians -> full angle in degrees
        fmul    dword [rsp]
        fstp    dword [rsp]
        mov     eax, [rsp]
        add     rsp, 8
.r:     ret
