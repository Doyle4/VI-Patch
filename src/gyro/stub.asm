; gyro aim cave entry (GYRO-AIM.md). Site 0x8412402 `cmp dword [rbx+0x5b0],0` (7 B) -> jmp gyro_entry.
; rax = scePadReadState result, rbx = pad object, rbp-0xA0 = ScePadData. Calls gyro() (gyro.c) for pad 0.
BITS 64
extern gyro, PAD0, GSTATE, RADIO, FCST, BACK
global gyro_entry
section .text
gyro_entry:
    push rax
    lea rcx, [rel PAD0]
    cmp rbx, rcx
    jne .done
    test eax, eax
    jne .done
    cmp byte [rbp-0x54], 0
    je .done
    lea rdi, [rbp-0xA0]
    lea rsi, [rel GSTATE]
    mov rdx, [rel RADIO]
    mov ecx, [rel FCST]
    mov r11, rsp
    and rsp, -16
    sub rsp, 16
    mov [rsp], r11
    call gyro
    mov rsp, [rsp]
.done:
    pop rax
    cmp dword [rbx+0x5b0], 0
    jmp BACK
