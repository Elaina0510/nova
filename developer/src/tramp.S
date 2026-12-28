    .syntax unified
    .thumb
    .text
    .global key_tramp
    .thumb_func
key_tramp:                          @ replaces "bl 0x164f82" at 0x1651da: r0 = firmware key struct
    push {r4, lr}
    mov r4, r0
    ldr r12, key_back
    blx r12                         @ the real key scan
    mov r0, r4
    bl key_after
    pop {r4, pc}
    .align 2
key_back: .word 0x164f83

    @ flip_tramp (the present hook at 0x966d08) moved to hud.c (hud_tramp): the HUD compositor owns that site now

    .global ip_tramp
    .thumb_func
ip_tramp:                           @ replaces "bl 0xf7024" at 0xe6842: r0 = type, r1 = index -> r0 = register image
    push {r4, r5, r6, lr}
    mov r4, r0
    ldr r12, ip_fn
    blx r12                         @ the firmware's own lookup
    mov r5, r0
    mov r1, r4
    bl ip_edit                      @ ip_edit(image, type): must be short and re-entrant (IP tasks 34/35)
    mov r0, r5
    pop {r4, r5, r6, pc}
    .align 2
ip_fn: .word 0xf7025

    .global nv_store32
    .thumb_func
nv_store32:                         @ void nv_store32(u32 addr, u32 value): one 32-bit store, also to an unaligned address
    str r1, [r0]
    bx lr
    .global nv_icache_all
    .thumb_func
nv_icache_all:                      @ invalidate the instruction cache and branch predictor on ALL cores (inner shareable)
    movs r0, #0
    mcr p15, 0, r0, c7, c1, 0       @ ICIALLUIS
    mcr p15, 0, r0, c7, c1, 6       @ BPIALLIS
    dsb
    isb
    bx lr

    .global touch_tramp
    .thumb_func
touch_tramp:                        @ replaces "bl 0x3700f6" at 0x182408 (task 14): r0 = touch record, r1 = 0 -> r0 = "new event"
    push {r4, lr}
    ldr r12, touch_fn
    blx r12
    bl touch_after                  @ int touch_after(int new_event): what the firmware should see
    pop {r4, pc}
    .align 2
touch_fn: .word 0x3700f7

    .global og_disp_tramp
    .thumb_func
og_disp_tramp:                      @ replaces strd r6, r7, [sp] in disp size/aspect helper: r4=res, [sp]=asp
    strd r6, r7, [sp]
    push {r0, r1, r2, r3, r4, lr}
    mov r0, r4
    add r1, sp, #24
    bl og_disp_fix
    pop {r0, r1, r2, r3, r4, pc}

    .global og_disp_height_tramp
    .thumb_func
og_disp_height_tramp:               @ replaces movw r1,#0x1020 in disp size helper; skips mov r0,fp (0xf97d8)
    push {r4, lr}
    bl og_disp_kind169              @ v6: kind 8 (16:9 full width) -> (4592, 2584)
    cbz r0, 3f
    movw r1, #0x11f0
    movw r0, #0x0a18
    b 2f
3:  bl og_43_active_v13
    movw r1, #0x1020
    cbz r0, 1f
    movw r0, #0x0c18
    b 2f
1:  mov r0, r11
2:  ldr ip, =0x000f97da
    orr ip, ip, #1
    pop {r4, lr}
    bx ip
    .align 2

    .global lens_tramp
    .thumb_func
lens_tramp:                         @ replaces "b.w 0x2676d8" at 0x268668 (v1.2 -> 0x2686ec v1.3)
    push {r0, r1, r2, r3, lr}
    bl snap_lens_hook_step
    pop {r0, r1, r2, r3, lr}
    push {r4, lr}
    ldr ip, lens_back
    blx ip
    bl snap_lens_hook_after
    pop {r4, pc}
    .align 2
lens_back: .word 0x2676d9
