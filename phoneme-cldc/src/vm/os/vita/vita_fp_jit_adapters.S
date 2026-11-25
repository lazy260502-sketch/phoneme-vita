@ vita_fp_jit_adapters.S - integer-register adapters for the JIT's C calls (v04.66).
@
@ Kept in its own file, separate from vita_fp_overlay.S, because of who needs
@ the symbols:
@   vita_fp_overlay.S  is merged INTO Interpreter_arm.o by patch_interp.sh and is
@                      only referenced from inside that generated assembly, so
@                      the host loop generator never needs those names.
@   this file          is referenced from CodeGenerator_arm.cpp, i.e. from an
@                      ordinary VM object, so the symbols must exist while
@                      linking every VM consumer - including the 32-bit x86 host
@                      loop generator, which compiles the same C++ sources.
@                      Building it as a normal target object (see
@                      build/vita_arm/vita_arm.cfg) gives both links the real
@                      definitions instead of host stubs.
@
@ The assembler syntax and the register protocols are documented with the code.

@ ============================================================================
@ JIT adapters (v04.66)
@
@ Same problem as the interpreter, different word order, so the *_isoft
@ adapters above cannot be reused directly:
@
@   interpreter:  r0 = HIGH word, r1 = LOW word     (see the protocol note at
@                 the top of this file)
@   JIT:          r0 = LOW word,  r1 = HIGH word    (Value keeps the low half
@                 in lo_register and vsetup_c_args puts lo_register into the
@                 lower-numbered register; the result is read back with
@                 fmdrr(dst, r0, r1), i.e. dst_low <- r0)
@
@ Rather than swapping bytes in the generated code - which would have to be
@ repeated at every one of the 17 call sites and in the result path - these
@ entries take the JIT order, convert once, and tail-call the hard-float C
@ helper. `vmov Dd, Rt, Rt2` is Dd = {Rt2:Rt}, so with Rt=r0=LOW and
@ Rt2=r1=HIGH the very first instruction already produces the correct double.
@
@ Why this is needed at all: CodeGenerator_arm.cpp's call_simple_c_runtime()
@ passes floating point operands in integer registers, but the C helpers are
@ compiled -mfloat-abi=hard and neither read r0-r3 nor write them on return.
@ See the block comment above vita_fp_isoft_adapter() in CodeGenerator_arm.cpp.
@ ============================================================================

        @ double op double -> double  (r0:r1 op r2:r3 -> r0:r1, JIT order)
        .macro  JIT_DBL_BIN name
        .global \name\()_jit
        .type   \name\()_jit, %function
\name\()_jit:
        vmov    d0, r0, r1          @ a = {r0 = low, r1 = high}
        vmov    d1, r2, r3          @ b
        push    {r4, lr}
        bl      \name
        pop     {r4, lr}
        vmov    r0, r1, d0          @ r0 = low, r1 = high
        bx      lr
        .size   \name\()_jit, .-\name\()_jit
        .endm

        @ float op float -> float  (r0 op r1 -> r0, same order both ways)
        .macro  JIT_FLT_BIN name
        .global \name\()_jit
        .type   \name\()_jit, %function
\name\()_jit:
        vmov    s0, r0
        vmov    s1, r1
        push    {r4, lr}
        bl      \name
        pop     {r4, lr}
        vmov    r0, s0
        bx      lr
        .size   \name\()_jit, .-\name\()_jit
        .endm

        @ int result (compare), operands same layout as the binary forms
        .macro  JIT_DBL_CMP name
        .global \name\()_jit
        .type   \name\()_jit, %function
\name\()_jit:
        vmov    d0, r0, r1
        vmov    d1, r2, r3
        push    {r4, lr}
        bl      \name
        pop     {r4, pc}
        .size   \name\()_jit, .-\name\()_jit
        .endm

        .macro  JIT_FLT_CMP name
        .global \name\()_jit
        .type   \name\()_jit, %function
\name\()_jit:
        vmov    s0, r0
        vmov    s1, r1
        push    {r4, lr}
        bl      \name
        pop     {r4, pc}
        .size   \name\()_jit, .-\name\()_jit
        .endm

        @ double -> double (sin/cos/tan/sqrt/ceil/floor)
        .macro  JIT_MATH1 name
        .global \name\()_jit
        .type   \name\()_jit, %function
\name\()_jit:
        vmov    d0, r0, r1
        push    {r4, lr}
        bl      \name
        pop     {r4, lr}
        vmov    r0, r1, d0
        bx      lr
        .size   \name\()_jit, .-\name\()_jit
        .endm

        JIT_DBL_BIN jvm_dadd
        JIT_DBL_BIN jvm_dsub
        JIT_DBL_BIN jvm_dmul
        JIT_DBL_BIN jvm_ddiv
        JIT_DBL_BIN jvm_drem
        JIT_FLT_BIN jvm_fadd
        JIT_FLT_BIN jvm_fsub
        JIT_FLT_BIN jvm_fmul
        JIT_FLT_BIN jvm_fdiv
        JIT_FLT_BIN jvm_frem
        JIT_DBL_CMP jvm_dcmpl
        JIT_DBL_CMP jvm_dcmpg
        JIT_FLT_CMP jvm_fcmpl
        JIT_FLT_CMP jvm_fcmpg
        JIT_MATH1   jvm_sin
        JIT_MATH1   jvm_cos
        JIT_MATH1   jvm_tan
        JIT_MATH1   jvm_sqrt
        JIT_MATH1   jvm_ceil
        JIT_MATH1   jvm_floor

        @ ---- conversions --------------------------------------------------
        @ The argument side is always the JIT order; the result side depends on
        @ how many value bits the destination has.

        .global jvm_i2d_jit
        .type   jvm_i2d_jit, %function
jvm_i2d_jit:
        vmov    s0, r0
        vcvt.f64.s32 d0, s0
        vmov    r0, r1, d0
        bx      lr
        .size   jvm_i2d_jit, .-jvm_i2d_jit

        .global jvm_i2f_jit
        .type   jvm_i2f_jit, %function
jvm_i2f_jit:
        vmov    s0, r0
        vcvt.f32.s32 s0, s0
        vmov    r0, s0
        bx      lr
        .size   jvm_i2f_jit, .-jvm_i2f_jit

        @ long -> double / float. A 64-bit integer cannot be converted with
        @ vcvt.f64.s32 (that is the 32-bit form), so these keep the plain
        @ integer-protocol C helper: jvm_l2d / jvm_l2f already take the jlong as
        @ r0=low, r1=high - exactly the AAPCS jlong order the JIT passes - and
        @ the *_isoft adapters above prove that layout works. Only the result
        @ has to be moved out of d0/s0, which is what these wrappers add.
        .global jvm_l2d_jit
        .type   jvm_l2d_jit, %function
jvm_l2d_jit:
        push    {r4, lr}
        bl      jvm_l2d
        pop     {r4, lr}
        vmov    r0, r1, d0           @ r0 = low, r1 = high (JIT order)
        bx      lr
        .size   jvm_l2d_jit, .-jvm_l2d_jit

        .global jvm_l2f_jit
        .type   jvm_l2f_jit, %function
jvm_l2f_jit:
        push    {r4, lr}
        bl      jvm_l2f
        pop     {r4, lr}
        vmov    r0, s0
        bx      lr
        .size   jvm_l2f_jit, .-jvm_l2f_jit

        .global jvm_f2d_jit
        .type   jvm_f2d_jit, %function
jvm_f2d_jit:
        vmov    s0, r0
        vcvt.f64.f32 d0, s0
        vmov    r0, r1, d0
        bx      lr
        .size   jvm_f2d_jit, .-jvm_f2d_jit

        .global jvm_f2i_jit
        .type   jvm_f2i_jit, %function
jvm_f2i_jit:
        b       jvm_f2i_isoft        @ saturating Java semantics, returns in r0

        .global jvm_f2l_jit
        .type   jvm_f2l_jit, %function
jvm_f2l_jit:
        vmov    s0, r0
        push    {r4, lr}
        bl      jvm_f2l
        pop     {r4, pc}

        .global jvm_d2f_jit
        .type   jvm_d2f_jit, %function
jvm_d2f_jit:
        vmov    d0, r0, r1
        vcvt.f32.f64 s0, d0
        vmov    r0, s0
        bx      lr
        .size   jvm_d2f_jit, .-jvm_d2f_jit

        .global jvm_d2i_jit
        .type   jvm_d2i_jit, %function
jvm_d2i_jit:
        b       jvm_d2i_isoft

        .global jvm_d2l_jit
        .type   jvm_d2l_jit, %function
jvm_d2l_jit:
        vmov    d0, r0, r1
        push    {r4, lr}
        bl      jvm_d2l
        pop     {r4, pc}
