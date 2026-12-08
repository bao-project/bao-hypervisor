/**
 * RAM-only Bao image handoff for the RK3588 diagnostic receiver.
 *
 * The caller has already installed an identity mapping for the destination
 * image.  This routine itself must live outside that destination because the
 * copy overwrites the currently running Bao image.
 *
 * x0: source virtual address
 * x1: destination virtual address
 * x2: byte count (16- and 64-byte aligned for the current Linux image)
 * x3: physical entry address of the new Bao image
 */

.section ".text", "ax"
.align 2
.global rk3588_raw_copy_handoff
.global rk3588_raw_copy_handoff_end
.type rk3588_raw_copy_handoff, %function
rk3588_raw_copy_handoff:
        mov     x4, x0
        mov     x5, x1
        mov     x6, x2
        add     x9, x1, x2
        cbz     x2, 3f

1:
        ldp     x7, x8, [x4], #16
        stp     x7, x8, [x5], #16
        subs    x6, x6, #16
        b.ne    1b

        /* Make the new image visible to the instruction side. */
3:
        mov     x4, x1
2:
        dc      cvac, x4
        add     x4, x4, #64
        cmp     x4, x9
        b.lo    2b
        dsb     sy
        ic      iallu
        dsb     sy
        isb

        /* Enter the new image exactly as U-Boot would enter it. */
        mov     x0, xzr
        movz    x1, #0x8000, lsl #16
        mov     x9, xzr
        br      x3

rk3588_raw_copy_handoff_end:
.size rk3588_raw_copy_handoff, rk3588_raw_copy_handoff_end-rk3588_raw_copy_handoff
