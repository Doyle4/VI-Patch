; Dismemberment row (payload, own block): bullet cut chance = max(game chance, DM_CH). GORE.md / issue #170.
; site 0x50F36D2 (vxorps xmm1,xmm1,xmm1 ; vucomiss xmm0,xmm1) -> jmp here. DM_CH (float 0..1) is written by dm_tick.
BITS 64
ORG 0xE803000
%define DM_CH 0xE803038
    vmaxss xmm0, xmm0, [rel $$ + (DM_CH - 0xE803000)]
    vxorps xmm1, xmm1, xmm1
    vucomiss xmm0, xmm1
    jmp 0x50F36DA
