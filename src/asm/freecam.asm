; GTA VI (PPSA38500 v01.002.001) Freecam 1.0 by SoftCastleCode: R3 + D-pad Left = free camera on / off.
; Build: nasm -f bin -o freecam.bin freecam.asm   (bytes go to RVA CAVE; XML address = RVA + 0x400000)
;
; While it is on:
;   left stick  = move (forward / back / sideways, where the camera looks)
;   right stick = look
;   R1 / L1     = up / down (world vertical)
;   R2 (analog) = faster, up to x5        L2 (analog) = slower, down to x0.1
;   D-pad Up / Down = base speed x2 / /2 (0.25 .. 128 m/s, kept by the payload in /data/vi-patch/freecam.txt)
; The game keeps running (animations, cutscenes, traffic); pad 1 input is hidden from the game, so the
; character stands still.
;
; Hooks (research/FREECAM.md):
;   H_PAD 0x840F873  mov rdi,[rip+..] (7 bytes) in the per-frame pad manager update 0x840F780, right after the
;                    4 CPad::Update calls (0x84123B0). Reads pad 1 (0xE063630), moves the camera, then zeroes pad 1
;                    input while the freecam is on. (Not 0x6F545CB: that pad loop only opens the pads at boot.)
;   H_CAM 0xA79B4C   lea r14,[rbp-0xe80] (7 bytes) in the camera / viewport update 0xA776F0, just before the
;                    stack camFrame [rbp-0xe80] is copied to the viewport (and from there to the render slots and
;                    the TAA previous frame). Writes right / forward / up / position (xyz; w kept) there and in the
;                    global game camera frame 0xD826970 (read directly by hair / fur and other systems).
; Pad 1 layout: +0x30 held bits (L2 1, R2 2, L1 4, R1 8, R3 0x400, Up 0x1000, Right 0x2000, Down 0x4000,
;   Left 0x8000), +0x38 LX, +0x3C LY (forward -1), +0x40 RX, +0x44 RY (up -1), +0x48 + 4*bit analog buttons,
;   +0x43C..+0x454 same sticks / triggers again; +0x454.. connection flags, dead zones: never touch.
; Camera: Z up; right = forward x up. yaw 0 looks along +Y, positive turns left.
; Frame time: u32 microseconds at 0xE3BE220.
; State: S = RVA 0xE7C7E00 (bss tail, zero at start; VI-Patch uses 0xE7C7200..0xE7C7840, 0xE7C7D00.., 0xE7C7F00..).
; No imports, no calls out of the cave, no data in the cave (execute-only). GPRs other than the free ones at H_PAD
; are kept.

bits 64
%ifndef CAVE
%define CAVE 0x8F6B000
%endif
org CAVE
%define RVA(x) ($$ + (x) - CAVE)

; Code pages are execute-only on the PS5 (reading them = XO_VIOLATION crash, test 2): every constant is an
; immediate. KF xmm, float: xmm low lane = float (uses r10d).
; CP3 src, dst: copy x y z (12 bytes) of S+src to [dst], w of dst kept (uses rax)
%macro CP3 2
        mov     rax, [rsi+%1]
        mov     [%2], rax
        mov     eax, [rsi+%1+8]
        mov     [%2+8], eax
%endmacro
%macro KF 2
        mov     r10d, __float32__(%2)
        vmovd   %1, r10d
%endmacro

%define PAD0      0xE063630
%define PAD_NEXT  0xE064D48     ; qword operand of the replaced H_PAD instruction
%define GCAM      0xD826970     ; game camera frame: right, forward, up, pos
%define FRAME_US  0xE3BE220
%define S         0xE7C7E00

%define RET_PAD   0x840F87A
%define RET_CAM   0xA79B53

; S layout
%define ST_ON     0x00          ; u32 freecam on
%define ST_PREV   0x04          ; u32 held bits last frame
%define ST_NPAD   0x08          ; u32 H_PAD hits
%define ST_NCAM   0x0C          ; u32 H_CAM hits
%define ST_NCAMON 0x10          ; u32 H_CAM hits while on
%define ST_SUPP   0x14          ; u32 hide input until R3 / Left are released (after switching off)
%define ST_YAW    0x18
%define ST_PITCH  0x1C
%define ST_POS    0x20          ; x y z (w unused)
%define ST_RIGHT  0x30
%define ST_FWD    0x40
%define ST_UP     0x50
%define ST_SPEED  0x60          ; f32 m/s (0 = default); the payload sets it from freecam.txt and saves it back
%define ST_LOOK   0x64          ; f32 rad/s at full stick (0 = default)
%define ST_NTOG   0x68          ; u32 number of switches (the payload shows a notification)
%define ST_TMP    0x70          ; 4 x f32 scratch

%define B_TOGGLE  0x8400        ; R3 + Left
%define B_UP      0x1000
%define B_DOWN    0x4000

; ---- H_PAD: free here: rax rcx rdx rsi rdi r8-r11, xmm0-15 (after a call; flags are set again by test rdi,rdi)
pad_hook:
        lea     rsi, [rel RVA(S)]
        lea     rdi, [rel RVA(PAD0)]
        inc     dword [rsi+ST_NPAD]
        mov     r8d, [rdi+0x30]                 ; held now
        mov     r9d, [rsi+ST_PREV]              ; held last frame
        mov     [rsi+ST_PREV], r8d
        mov     eax, r8d
        and     eax, B_TOGGLE
        cmp     eax, B_TOGGLE
        jne     .run
        mov     eax, r9d
        and     eax, B_TOGGLE
        cmp     eax, B_TOGGLE
        je      .run                            ; still held from before
        xor     dword [rsi+ST_ON], 1
        inc     dword [rsi+ST_NTOG]
        mov     dword [rsi+ST_SUPP], 1
        cmp     dword [rsi+ST_ON], 0
        je      .run
        call    init_from_game
.run:   cmp     dword [rsi+ST_ON], 0
        jne     .on
        cmp     dword [rsi+ST_SUPP], 0
        je      .out
        test    r8d, B_TOGGLE
        jnz     .hide
        mov     dword [rsi+ST_SUPP], 0
        jmp     .out
.on:    call    update
.hide:  mov     dword [rdi+0x30], 0
        vxorps  xmm0, xmm0, xmm0
        vmovups [rdi+0x38], xmm0                ; 0x38..0x88: sticks, triggers, analog buttons
        vmovups [rdi+0x48], xmm0
        vmovups [rdi+0x58], xmm0
        vmovups [rdi+0x68], xmm0
        vmovups [rdi+0x78], xmm0
        vmovups [rdi+0x43C], xmm0               ; second copy of LX LY RX RY L2 R2 (+0x43C..+0x454) only:
        vmovq   [rdi+0x44C], xmm0               ; +0x454.. holds connection flags and stick dead zones (0.206),
                                                ; which the game does not write every frame (test 3: zeroing
                                                ; them = "controller disconnected", drift, dead sticks)
.out:   mov     rdi, [rel RVA(PAD_NEXT)]        ; the original instruction
        jmp     RVA(RET_PAD)

; ---- start where the game camera is: position, yaw = atan2(-fx, fy), pitch = asin(fz)
init_from_game:
        vmovups xmm0, [rel RVA(GCAM+0x30)]
        vmovups [rsi+ST_POS], xmm0
        mov     dword [rsi+ST_POS+12], 0
        fld     dword [rel RVA(GCAM+0x10)]      ; fx
        fchs
        fld     dword [rel RVA(GCAM+0x14)]      ; fy
        fpatan                                  ; atan2(-fx, fy)
        fstp    dword [rsi+ST_YAW]
        fld     dword [rel RVA(GCAM+0x18)]      ; fz
        fld1
        fld     st1
        fmul    st0, st0                        ; fz^2, 1, fz
        fsubp   st1, st0                        ; 1 - fz^2, fz
        fabs
        fsqrt
        fpatan                                  ; atan2(fz, sqrt(1 - fz^2))
        fstp    dword [rsi+ST_PITCH]
        ret

; ---- one frame while on. rdi = pad 1 (not zeroed yet), rsi = S, r8d = held, r9d = held last frame
update:
        mov     eax, [rel RVA(FRAME_US)]
        vcvtsi2ss xmm7, xmm7, rax
        KF      xmm8, 0.000001
        vmulss  xmm7, xmm7, xmm8
        KF      xmm8, 0.1
        vminss  xmm7, xmm7, xmm8                ; dt (s), at most 0.1
        vxorps  xmm5, xmm5, xmm5
        ; look
        vmovss  xmm6, [rsi+ST_LOOK]
        vucomiss xmm6, xmm5
        jne     .lk
        KF      xmm6, 2.0
.lk:    vmulss  xmm6, xmm6, xmm7
        vmulss  xmm0, xmm6, [rdi+0x40]          ; RX
        vmovss  xmm1, [rsi+ST_YAW]
        vsubss  xmm1, xmm1, xmm0
        vmovss  [rsi+ST_YAW], xmm1
        vmulss  xmm0, xmm6, [rdi+0x44]          ; RY (up = -1)
        vmovss  xmm1, [rsi+ST_PITCH]
        vsubss  xmm1, xmm1, xmm0
        KF      xmm8, 1.5
        vminss  xmm1, xmm1, xmm8
        KF      xmm8, -1.5
        vmaxss  xmm1, xmm1, xmm8
        vmovss  [rsi+ST_PITCH], xmm1
        ; speed: base (D-pad steps) * (1 + 4 R2) * (1 - 0.9 L2) * dt
        vmovss  xmm4, [rsi+ST_SPEED]
        vucomiss xmm4, xmm5
        jne     .sp
        KF      xmm4, 5.0
.sp:    mov     eax, r9d
        not     eax
        and     eax, r8d                        ; pressed this frame
        test    eax, B_UP
        jz      .nu
        vaddss  xmm4, xmm4, xmm4
.nu:    test    eax, B_DOWN
        jz      .nd
        KF      xmm8, 0.5
        vmulss  xmm4, xmm4, xmm8
.nd:    KF      xmm8, 128.0
        vminss  xmm4, xmm4, xmm8
        KF      xmm8, 0.25
        vmaxss  xmm4, xmm4, xmm8
        vmovss  [rsi+ST_SPEED], xmm4
        vmulss  xmm0, xmm4, [rdi+0x4C]          ; R2
        KF      xmm8, 4.0
        vfmadd231ss xmm4, xmm0, xmm8            ; speed * (1 + 4 R2)
        vmulss  xmm1, xmm4, [rdi+0x48]          ; L2
        KF      xmm8, 0.9
        vfnmadd231ss xmm4, xmm1, xmm8           ; * (1 - 0.9 L2)
        vmulss  xmm4, xmm4, xmm7                ; metres this frame
        ; basis from yaw / pitch
        mov     r10d, 0x80000000
        vmovd   xmm9, r10d                      ; sign bit, for negation
        fld     dword [rsi+ST_PITCH]
        fsincos                                 ; cos p, sin p
        fstp    dword [rsi+ST_TMP+0]            ; cp
        fstp    dword [rsi+ST_TMP+4]            ; sp
        fld     dword [rsi+ST_YAW]
        fsincos
        fstp    dword [rsi+ST_TMP+8]            ; cy
        fstp    dword [rsi+ST_TMP+12]           ; sy
        vmovss  xmm0, [rsi+ST_TMP+0]            ; cp
        vmovss  xmm1, [rsi+ST_TMP+4]            ; sp
        vmovss  xmm2, [rsi+ST_TMP+8]            ; cy
        vmovss  xmm3, [rsi+ST_TMP+12]           ; sy
        vmovss  [rsi+ST_RIGHT+0], xmm2          ; right = (cy, sy, 0)
        vmovss  [rsi+ST_RIGHT+4], xmm3
        mov     dword [rsi+ST_RIGHT+8], 0
        mov     dword [rsi+ST_RIGHT+12], 0
        vmulss  xmm6, xmm3, xmm0                ; forward = (-sy cp, cy cp, sp)
        vxorps  xmm6, xmm6, xmm9
        vmovss  [rsi+ST_FWD+0], xmm6
        vmulss  xmm6, xmm2, xmm0
        vmovss  [rsi+ST_FWD+4], xmm6
        vmovss  [rsi+ST_FWD+8], xmm1
        mov     dword [rsi+ST_FWD+12], 0
        vmulss  xmm6, xmm3, xmm1                ; up = (sy sp, -cy sp, cp)
        vmovss  [rsi+ST_UP+0], xmm6
        vmulss  xmm6, xmm2, xmm1
        vxorps  xmm6, xmm6, xmm9
        vmovss  [rsi+ST_UP+4], xmm6
        vmovss  [rsi+ST_UP+8], xmm0
        mov     dword [rsi+ST_UP+12], 0
        ; move: pos += forward * (-LY * d) + right * (LX * d); z += (R1 - L1) * d
        vmulss  xmm0, xmm4, [rdi+0x3C]          ; LY * d
        vbroadcastss xmm0, xmm0
        vmulss  xmm1, xmm4, [rdi+0x38]          ; LX * d
        vbroadcastss xmm1, xmm1
        vmovups xmm2, [rsi+ST_POS]
        vfnmadd231ps xmm2, xmm0, [rsi+ST_FWD]
        vfmadd231ps xmm2, xmm1, [rsi+ST_RIGHT]
        vmovss  xmm0, [rdi+0x54]                ; R1
        vsubss  xmm0, xmm0, [rdi+0x50]          ; - L1
        vmulss  xmm0, xmm0, xmm4
        vmovups [rsi+ST_POS], xmm2
        vaddss  xmm0, xmm0, [rsi+ST_POS+8]
        vmovss  [rsi+ST_POS+8], xmm0
        ret

; ---- H_CAM: keeps every GPR (flags are dead here: lea / mov / call follow)
cam_hook:
        push    rax
        push    rsi
        lea     rsi, [rel RVA(S)]
        inc     dword [rsi+ST_NCAM]
        cmp     dword [rsi+ST_ON], 0
        je      .o
        inc     dword [rsi+ST_NCAMON]
        CP3     ST_RIGHT, rbp-0xe80             ; stack camFrame -> viewport, render slots, TAA
        CP3     ST_FWD,   rbp-0xe70
        CP3     ST_UP,    rbp-0xe60
        CP3     ST_POS,   rbp-0xe50
        CP3     ST_RIGHT, rel RVA(GCAM+0x00)    ; global game camera frame, read directly by hair / fur and
        CP3     ST_FWD,   rel RVA(GCAM+0x10)    ; other systems (test 4). The game writes it again every frame,
        CP3     ST_UP,    rel RVA(GCAM+0x20)    ; so switching off gives the game camera back at once.
        CP3     ST_POS,   rel RVA(GCAM+0x30)
.o:     pop     rsi
        pop     rax
        lea     r14, [rbp-0xe80]                ; the original instruction
        jmp     RVA(RET_CAM)
