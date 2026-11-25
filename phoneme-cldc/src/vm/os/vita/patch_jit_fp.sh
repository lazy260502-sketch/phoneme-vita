#!/bin/bash
# patch_jit_fp.sh <libcldc_vm.a>
#
# Adds vita_fp_jit_adapters.o to the archive as its own member (v04.66).
#
# WHY A SEPARATE MEMBER, AND WHY HERE
# CodeGenerator_arm.cpp routes every C-called floating point operation through
# call_simple_c_runtime(), which passes the operands and reads the result in
# INTEGER registers. The C helpers it used to call (jvm_drem, jvm_d2i, jvm_sqrt
# ...) are compiled -mfloat-abi=hard, so they read d0/d1 and return in d0, and
# every such operation produced garbage - log198's JitSelfTest showed exactly
# that: pass1 (interpreter) 20/20, pass2/pass3 (JIT) 5/20, with the passing
# cases being precisely the ones emitted as inline VFP instructions.
# vita_fp_jit_adapters.S bridges the two conventions.
#
# It cannot be a normal target object: the build's Obj_Files list is reset by
# the generated Dependencies file (which is included AFTER vita_arm.cfg), so an
# `Obj_Files +=` in the cfg is silently discarded - the same trap documented for
# loopgen_host_stubs. Adding the object as an archive member at pack time, the
# way patch_kni_fp.sh already does for vita_kni_fp_overlay.o, sidesteps that.
#
# Idempotent: `ar r` replaces a member of the same name, and the nm check below
# fails the build if a symbol ends up defined twice.
set -eo pipefail
L=$1
[ -f "$L" ] || { echo "usage: $0 libcldc_vm.a" >&2; exit 2; }
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${VITASDK:?VITASDK not set (source build_env.sh)}"
P="$VITASDK/bin/arm-vita-eabi"
L="$(cd "$(dirname "$L")" && pwd)/$(basename "$L")"

SYMS="dadd dsub dmul ddiv drem fadd fsub fmul fdiv frem dcmpl dcmpg fcmpl fcmpg \
      sin cos tan sqrt ceil floor i2d i2f f2d d2f l2d l2f f2l d2l d2i f2i"

T=$(mktemp -d); trap "rm -rf '$T'" EXIT

"$P-gcc" -c -march=armv7-a -mcpu=cortex-a9 -mfloat-abi=hard -mfpu=vfpv3 \
    "$HERE/vita_fp_jit_adapters.S" -o "$T/vita_fp_jit_adapters.o" \
    || { echo "patch_jit_fp: assemble failed" >&2; exit 1; }
( cd "$T" && "$P-ar" r "$L" vita_fp_jit_adapters.o ) \
    || { echo "patch_jit_fp: ar r failed" >&2; exit 1; }

# Every adapter must be defined exactly once in the whole archive. A zero means
# the assembly silently dropped an entry; more than one means the object was
# added twice through different paths.
# NOT "nm | grep -q" (SIGPIPE + pipefail): store the output, then count.
NM_ALL="$("$P-nm" "$L" 2>/dev/null || true)"
bad=0
for h in $SYMS; do
    n=$(printf '%s\n' "$NM_ALL" | grep -c " T jvm_${h}_jit\$" || true)
    if [ "$n" -ne 1 ]; then
        echo "patch_jit_fp: jvm_${h}_jit defined $n times" >&2
        bad=1
    fi
done
[ "$bad" -eq 0 ] || exit 1
echo "   patch_jit_fp: OK (30 JIT FP adapters, each defined once)"
