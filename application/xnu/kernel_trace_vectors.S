/* Fatal bootstrap diagnostics only. Installed around console takeover and kept
 * installed across the TTBR0 switch and pmap_bootstrap, because the marks that
 * follow them are how the handoff proves the sidecar, this capsule and the
 * inherited framebuffer are still reachable. The original XNU vectors are
 * restored by yukino_trace_disable() once arm_vm_init has returned.
 * No thread, SIMD state, faulting stack or kernel panic machinery required. */
.text
.p2align 11
.globl _yukino_trace_vectors
_yukino_trace_vectors:
.rept 16
    b Lyukino_console_fault
    .p2align 7
.endr
Lyukino_console_fault:
    msr daifset, #15
    adrp x16, _yukino_trace_fault_capsule@page
    add x16, x16, _yukino_trace_fault_capsule@pageoff
    ldp x17, x16, [x16]
    cbz x17, Lyukino_console_fault_halt
    cbz x16, Lyukino_console_fault_halt
    mov sp, x16
    mov x0, #255
    mrs x1, esr_el1
    mrs x2, elr_el1
    mrs x3, far_el1
    blr x17
Lyukino_console_fault_halt:
    wfe
    b Lyukino_console_fault_halt
