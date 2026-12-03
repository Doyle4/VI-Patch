; GTA VI (PPSA38500 v01.002.001) view cave part 2: isfp at RVA 0x8F6BFA8 (free tail of the last text page,
; after fg4 0x8F6BA00..0x8F6BFA7, before the R segment 0x8F6C000). Called by fov.asm (nsel). Build: build_fov.py.
; ZF = 1 when the view-mode controller says FIRST PERSON (int +0x98 == 2; FIRSTPERSON.md, set by the game's own
; toggle and by our "First person" patch R3 + D-pad Right). Keeps every GPR.
; Registry walk (as the camera function at 0xA795B5, FIRSTPERSON.md "registry"): count u32 0xD827360, table u64
; 0xD827368, key 0x2b95ea5e, group g = 0x572bd4 & (count-1), group base = table + g*0x110, slot s key at
; +0x10+s*16, value at +0x18+s*16. Only the home group is scanned (16 slots) and the control bytes are not read
; (space): if the key ever sits in an overflow group, first person reads as "no" (falls back to the 3rd person
; value) [guess: home group, as for a key inserted early].
; Licence GPL-3.0.

bits 64
%ifndef ORG_
%define ORG_ 0x8F6BFA8
%endif
org ORG_
%define RVA(x) ($$ + (x) - ORG_)
%define REG_CNT      0xD827360
%define REG_TBL      0xD827368
%define VM_KEY       0x2b95ea5e
%define VM_HASH      0x572bd4

isfp:   push    rax
        push    rcx
        mov     ecx, [rel RVA(REG_CNT)]
        jecxz   .no
        dec     ecx
        and     ecx, VM_HASH
        imul    rax, rcx, 0x110
        mov     rcx, [rel RVA(REG_TBL)]
        jrcxz   .no
        add     rax, rcx                ; group base
        push    16
        pop     rcx
.s:     cmp     dword [rax+0x10], VM_KEY
        je      .f
        add     rax, 0x10
        loop    .s
.no:    test    rsp, rsp                ; ZF = 0
        jmp     .d
.f:     mov     rax, [rax+0x18]
        test    rax, rax
        jz      .no
        cmp     dword [rax+0x98], 2     ; ZF = first person
.d:     pop     rcx
        pop     rax
        ret
