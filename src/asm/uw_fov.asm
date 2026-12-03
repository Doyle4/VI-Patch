; GTA VI (PPSA38500 v01.002.001) ultrawide: projection caves (nasm, flat binary at CAVE).
; Build: build_uw.py (passes -DMODE=0/1 and the float constants below as -D values).
;
; Method ported from Kemerd / VIctory-NVIDIA-RT (GPL-3), crates/victory-gpu/src/aspect.rs:
;   - projection() filter: only a projection whose aspect sits at the console 16:9 within 2 %
;     (CONSOLE_ASPECT, ASPECT_TOLERANCE) is touched; anything else (shadow cascades, cube maps,
;     orthographic UI) is left alone;
;   - tune(): keep the vertical field the game authored and widen the horizontal one
;     (_11 = _22 / target aspect).
; VIctory rewrites the finished matrix in memory on PC. On PS5 we do the same maths one step
; earlier, where RAGE builds the matrix (grcViewport, see ULTRAWIDE.md), so every value derived
; from it (tanH/tanV, both projection matrices, the previous-frame copy, frustum) agrees.
;
; MODE 0 = letterbox (16:9 TV): aspect stays 16:9, vertical FOV becomes 2*atan(K*tan(fov/2)),
;          K = 2160 / band rows. The middle band then shows exactly the game's vertical FOV and
;          K times the horizontal extent; the bars cave paints the rows outside the band black.
; MODE 1 = anamorphic (ultrawide screen set to stretch a 16:9 signal): aspect := TARGET, the
;          vertical FOV is kept (VIctory's _11 = _22 / aspect exactly).
;
; Rules kept: no data reads from the cave (execute-only page): constants are immediates; the
; only memory read is GTA's own stack frame / bss. No imports are called (x87 fptan/fpatan
; for tan/atan), so no stack alignment is needed. Licence of this file: GPL-3.0 (derived logic).

bits 64
%ifndef CAVE
%define CAVE 0x8F6A220
%endif
org CAVE
%define RVA(x) ($$ + (x) - CAVE)

%define G_ASPECT     0xE7BBB18      ; float: display aspect (w/h), written by 0x3F73E17 / 0x6F78180
%define G_DEBUGFLAGS 0xD826A14      ; byte tested by the original instruction at 0xA78625

; return addresses (instruction after each patched one)
%define RET_C1  0xA7A363
%define RET_C2  0xA7A454
%define RET_R1  0xA7862C
%define RET_P1  0x196C044
%define RET_A1  0xA7A314

%if MODE == 0
; ---- C1: hook 0xA7A35B  (was: vmovss xmm0, [rbp-0xe30] = camera frame FOV -> viewport +0x6d8)
c1:
        push    rax
        mov     eax, [rbp-0xee0]        ; display aspect copy of this function
        sub     eax, ASP_LO
        cmp     eax, ASP_RANGE
        mov     eax, [rbp-0xe30]        ; FOV (degrees, vertical)
        ja      .k
        call    widen
.k:     vmovd   xmm0, eax
        pop     rax
        jmp     RVA(RET_C1)

; ---- C2: hook 0xA7A44C  (was: vmovsd xmm0, [rbp-0xe30] = {FOV, near} -> viewport +0x880, the
;          "previous frame" pair used for the second (motion) projection next frame)
c2:
        push    rax
        mov     eax, [rbp-0xee0]
        sub     eax, ASP_LO
        cmp     eax, ASP_RANGE
        mov     eax, [rbp-0xe30]
        ja      .k
        call    widen
.k:     vmovd   xmm0, eax
        vpinsrd xmm0, xmm0, [rbp-0xe2c], 1
        pop     rax
        jmp     RVA(RET_C2)

; ---- R1: hook 0xA78625  (was: test byte [0xD826A14], 4) right after the camera frame was
;          pushed to the render buffer slot 0xDCC8350 + 0x1CC0 + idx*0xB0 (rbx = 0xDCC8350,
;          r12 = idx). Widens that slot's FOV (+0x50) so render-side users (screen-size / LOD
;          code such as 0x1943E7D, which pairs it with the viewport aspect) match the projection.
r1:
        push    rax
        push    rcx
        mov     eax, [rel RVA(G_ASPECT)]
        sub     eax, ASP_LO
        cmp     eax, ASP_RANGE
        ja      .k
        imul    rcx, r12, 0xB0
        add     rcx, rbx
        mov     eax, [rcx+0x1CC0+0x50]
        call    widen
        mov     [rcx+0x1CC0+0x50], eax
.k:     pop     rcx
        pop     rax
        test    byte [rel RVA(G_DEBUGFLAGS)], 4     ; the original instruction (sets the flags)
        jmp     RVA(RET_R1)
%endif

; ---- P1: hook 0x196C03C  (was: vmovss [rbx+0x6dc], xmm1) = the join in grcViewport::Perspective
;          (0x196C010: xmm0 fov, xmm1 aspect, xmm2 near, xmm3 far; aspect 0 = from the window).
p1:
        vmovd   eax, xmm1
        sub     eax, ASP_LO
        cmp     eax, ASP_RANGE
        ja      .k
%if MODE == 0
        vmovd   eax, xmm0
        call    widen
        vmovd   xmm0, eax
%else
        mov     eax, TARGET
        vmovd   xmm1, eax
%endif
.k:     vmovss  [rbx+0x6dc], xmm1
        jmp     RVA(RET_P1)

%if MODE == 1
; ---- A1: hook 0xA7A30C  (was: vmovss xmm1, [0xE7BBB18]) = the display aspect the camera
;          function copies to [rbp-0xee0] (current) and later to +0x88c (previous frame).
a1:
        vmovss  xmm1, [rel RVA(G_ASPECT)]
        vmovd   eax, xmm1
        sub     eax, ASP_LO
        cmp     eax, ASP_RANGE
        ja      .k
        mov     eax, TARGET
        vmovd   xmm1, eax
.k:     jmp     RVA(RET_A1)
%endif

%if MODE == 0
; ---- widen: eax = FOV bits (degrees) -> eax = 2*atan(K*tan(FOV/2)) bits. Keeps every other
;      register. FOV outside (0, 160) is returned unchanged.
widen:
        cmp     eax, FOV_MAX
        jae     .r                      ; >= 160, negative, NaN
        test    eax, eax
        jz      .r
        sub     rsp, 8
        mov     [rsp], eax
        fld     dword [rsp]
        mov     dword [rsp], PI_360     ; pi/360: degrees -> half angle in radians
        fmul    dword [rsp]
        fptan                           ; st0 = 1, st1 = tan
        fstp    st0
        mov     dword [rsp], KFAC
        fmul    dword [rsp]
        fld1
        fpatan                          ; atan(st1 / 1)
        mov     dword [rsp], R360_PI    ; 360/pi: half angle in radians -> full angle in degrees
        fmul    dword [rsp]
        fstp    dword [rsp]
        mov     eax, [rsp]
        add     rsp, 8
.r:     ret
%endif
