#!/bin/bash
#==============================================================================
# rebuild_vm.sh - Rebuild the CLDC VM (libcldc_vm.a) for PS Vita
#
# Verified recipe from the 2026-09-02 rebuild campaign. See VM_BUILD.md
# for the reasoning behind every step. Run after changing any
# phoneme-cldc/src/**.cpp|.hpp.
#
# Usage:
#   ./rebuild_vm.sh            # target VM + repack library
#   ./rebuild_vm.sh tools      # rebuild host loopgen/romgen only (if broken)
#   ./rebuild_vm.sh clean      # remove target objects (library kept)
#==============================================================================
set -eo pipefail

# Paths (J2ME_ROOT / JDK_DIR / VITASDK) come from build_env.sh; the rest are
# derived from J2ME_ROOT. No hard-coded machine path.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$SCRIPT_DIR/build_env.sh"

CLDC="$J2ME_ROOT/phoneme-cldc"
BD=$CLDC/build/vita_arm
L=$BD/dist/lib/libcldc_vm.a
AR="$VITASDK/bin/arm-vita-eabi-ar"
AS="$VITASDK/bin/arm-vita-eabi-as"
FLAVOR=release            # debug=AZZERT gaps; product=compiler member; release=OK
# 2026-09-03: FLAVOR=release gives CPP_DEF_FLAGS_release="" (jvm.make:834),
# so -DPRODUCT is NOT added automatically. The library baseline is a
# PRODUCT-ABI build (no Traps* symbols, no ...Ev signatures). Every target
# object MUST be compiled with the same ABI: -DPRODUCT -DROMIZING=1.
# Without it the new objects are ABI-incompatible with the old library
# members they replace (fillInStackTrace crash 2026-09-03).

# Objects that belong ONLY to the cldc_vm executable, never to the library.
# jvm.make LIB_OBJS (lines 1030-1048) explicitly subst's these out:
# Main_vita has main/module_start, ROMImage clashes with the MIDP-side
# ROMImage, the rest corrupt symbol pull-in (pte_osInit/ANI_Initialize
# link failures seen 2026-09-02).
# InterpreterSkeleton.o / OopMapsSkeleton.o are HOST loopgen/romgen stub
# tables (empty interpreter_dispatch_table() etc.) - they must never enter
# the Vita library (v01.28: repack pulled them in and the C-interpreter
# guard caught interpreter_dispatch_table leaking).
EXCLUDE="AsmStubs_x86_64.o|Interpreter_arm.o|InterpreterSkeleton.o|OopMapsSkeleton.o|ani.o|ani_bsd_socket.o|os_port.o|poolthread.o|BSDSocket.o|Main_vita.o|NativesTable.o|ROMImage.o|ReflectNatives.o|jvmspi.o|loopgen_host_stubs.o"

export JVMWorkSpace=$CLDC
export JVMBuildSpace=$CLDC/build
export JDK_DIR="$JDK_DIR"
export TOOLS_DIR="$J2ME_ROOT/phoneme_source/phoneME/tools"

die() { echo "FAIL: $*" >&2; exit 1; }

build_tools() {
    echo "== host loopgen/romgen (32-bit x86 via FORCE_GCC in cfg) =="
    cd $BD
    make -B BUILD_DIR_NAME=vita_arm IsLoopGen=true IsRomGen=false CLDCBUILD=fp \
         ENABLE_ENABLING_CHECK=false -j1 loopgen
    [ -x $BD/loopgen/app/loopgen ] || die "loopgen missing"
    # 2026-10-13 fix: romgen must be IsRomGen=true, NOT IsLoopGen=true.
    # IsLoopGen=true (command line) leaks through romgen/app (its Makefile
    # writes IsRomGen=true) and triggers jvm.make:425 "override
    # ENABLE_INTERPRETER_GENERATOR := true", which defeats vita_arm.cfg's
    # "export ENABLE_INTERPRETER_GENERATOR := false" for romgen -> the
    # arch=c romgen compiles FloatSupport.hpp "class FloatSupport: public
    # SourceMacros" where SourceMacros only exists under arch=arm -> build
    # fails with "expected class-name before '{' token".
    make -B BUILD_DIR_NAME=vita_arm IsRomGen=true IsLoopGen=false ROMGENERATOR_DIR=romgen/app \
         CLDCBUILD=fp ENABLE_ENABLING_CHECK=false -j1 romgen
    [ -x $BD/dist/bin/romgen ] || die "romgen missing"
    "$BD/loopgen/app/loopgen" -generateoptimized +GenerateGNUCode \
        -outputdir "$BD/loopgen/app"
    echo "== host tools OK =="
}

build_target() {
    echo "== target VM objects (ARM, flavor=$FLAVOR) =="
    cd $BD
    mkdir -p target/$FLAVOR
    # Preseed host-object AsmStubs so vpath never feeds it to the ARM assembler
    cp romgen/app/AsmStubs_x86_64.o target/$FLAVOR/
    touch -d "2026-08-25" target/$FLAVOR/AsmStubs_x86_64.o
    # v04.67: Interpreter_arm.o is assembled from $(THIS_DIR)/Interpreter_arm.s, i.e. from the target
    # directory, but the file is produced by the loop generator into loopgen/app (and romgen/app during
    # the tools stage). Copy it across when the target copy is missing, which is the state right after
    # `clean`. This used to be papered over by never regenerating the member at all (see pack_lib).
    if [ ! -s target/$FLAVOR/Interpreter_arm.s ]; then
        for c in loopgen/app/Interpreter_arm.s romgen/app/Interpreter_arm.s; do
            if [ -s "$c" ]; then
                cp "$c" target/$FLAVOR/Interpreter_arm.s
                echo "   Interpreter_arm.s seeded from $c ($(wc -c < "$c") bytes)"
                break
            fi
        done
    fi
    # v04.67: keep the target stage from trying to rebuild the host ROM generator.
    #
    # jvm.make:598 has
    #     ifneq ($(IsRomGen), true)
    #     $(ROM_GENERATOR): $(MAKE) -s -C ../../romgen/app
    # so in the target stage this rule recurses into romgen/app, where the make runs under the TARGET
    # cfg - i.e. with the ARM cross toolchain - and links the x86 host objects sitting in that
    # directory: "BSDSocket.o: relocations in generic ELF (EM: 3)" / "file in wrong format". The
    # generator itself is a host tool that build_tools already built into dist/bin, and the target
    # stage only consumes it, so touching the binary is enough to keep the rule quiet.
    #
    # This is pre-existing (measured by stashing the v04.67 disassembler change and rebuilding the
    # same way: identical failure), not a side effect of the interpreter regeneration.
    if [ ! -s romgen/app/romgen ] && [ -s dist/bin/romgen ]; then
        cp dist/bin/romgen romgen/app/romgen
        echo "   romgen/app/romgen seeded from dist/bin/romgen (host tool, not rebuilt here)"
    fi
    touch -d "2030-01-01" romgen/app/romgen 2>/dev/null || true

    # Triple-clear on the command line is the core of this recipe:
    # FORCE_GCC=        else cfg's romgen branch swaps ALL compiler roles to
    #                   the host g++-11 -> "-marm unrecognized" on ARM sources
    # GNU_TOOLS_DIR=    else the cross prefix is lost -> bare g++, crt0 not found
    # CPP_DEF_FLAGS=    else "-B/usr/bin -m32 -DCROSS_GENERATOR=1" leaks in
    #
    # 2026-09-03 FIX: the bare "CPP_DEF_FLAGS=" was wrong in a subtle way.
    # A command-line variable in GNU make CANNOT be appended to by += in the
    # makefiles, so ALL of vita_arm.cfg's target-section CPP_DEF_FLAGS were
    # silently dropped: -DARM -DVITA -D__PSP2__, -Wno-narrowing -fpermissive,
    # -marm -march=armv7-a -mtune=cortex-a9 -mfloat-abi=hard -mfpu=vfpv3,
    # -DSUPPORTS_MEMORY_MAPPED_FILES=0 -DSUPPORTS_ADJUSTABLE_MEMORY_CHUNK=0
    # -DSUPPORTS_TIMER_THREAD=1 -DSUPPORTS_TIMER_INTERRUPT=0 -DUSE_VM_EXCEPTIONS=0
    # -DUSE_BSD_SOCKET=1. Result: objects were compiled as Thumb without
    # PRODUCT/ROMIZING -> mixed-generation library -> crash. The command line
    # must therefore carry the FULL flag set from vita_arm.cfg lines 232-254
    # plus -DPRODUCT (FLAVOR=release adds nothing) and -DROMIZING=1 (cfg only
    # exports ROMIZING=true as a make variable, not a -D).
    CPP_DEF_FLAGS_TARGET="-DPRODUCT -DROMIZING=1 -DARM -DVITA -D__PSP2__ \
        -DMSW_FIRST_FOR_DOUBLE=0 -DTARGET_MSW_FIRST_FOR_DOUBLE=0 -DMSW_FIRST_FOR_LONG=0 \
        -Wno-narrowing -fpermissive \
        -marm -march=armv7-a -mtune=cortex-a9 -mfloat-abi=hard -mfpu=vfpv3 \
        -DSUPPORTS_MEMORY_MAPPED_FILES=0 -DSUPPORTS_ADJUSTABLE_MEMORY_CHUNK=0 \
        -DSUPPORTS_TIMER_THREAD=1 -DSUPPORTS_TIMER_INTERRUPT=0 \
        -DUSE_VM_EXCEPTIONS=0 -DUSE_BSD_SOCKET=1"
    # 2026-11-04 FIX: -DMSW_FIRST_FOR_DOUBLE=1 -DMSW_FIRST_FOR_LONG=0 are
    # MANDATORY, and their absence broke the link rather than the behaviour.
    #
    # ROMImage.hpp:265-269 turns these into a link-time self check:
    #     #if MSW_FIRST_FOR_DOUBLE
    #     #define _ROM_LINKCHECK_MFFD _rom_linkcheck_mffd_true
    #     #else
    #     #define _ROM_LINKCHECK_MFFD _rom_linkcheck_mffd_false
    # and every object carries a reference to the symbol it was compiled
    # against. vita_arm.cfg:235 exports MSW_FIRST_FOR_DOUBLE := true, which is
    # what the FROZEN Interpreter_arm.o was built with, and _MergedSrc005.o is
    # where ObjectHeap/OsMemory end up. Compiling that member without the -D
    # leaves it defaulting to 0, so the archive contains both spellings:
    #     _MergedSrc005.o: defines _rom_linkcheck_mffd_false
    #     Interpreter_arm.o: U  _rom_linkcheck_mffd_true
    # and the final link dies with
    #     undefined reference to `_rom_linkcheck_mffd_true'
    # The self check is doing its job: it is telling us the two halves of the
    # VM disagree about double word order. Always pass both flags.
    # 2026-09-04 FIX: NEVER pass ENABLE_C_INTERPRETER=true. It compiles
    # Interpreter_c.cpp into _MergedSrc006, which brings a second, BSS
    # (zero-initialized) definition of jvm_fast_globals that silently
    # wins over Interpreter_arm.o's .data GP pointer table under
    # --allow-multiple-definition -> every r10-based GP-table access in
    # the fast interpreter reads garbage -> wild jumps into ROM bytecode
    # (the 0902-0904 launch-crash regression, root cause closed in v01.08).
    # It also moves SNI_*/StackmapGenerator*/fplib definitions into 006,
    # splitting the MergedSrc grouping away from the 8-31 baseline.
    make BUILD_DIR_NAME=vita_arm IsLoopGen=true \
         LOOP_GENERATOR_DIR=../../linux_arm/loopgen/app \
         ENABLE_ENABLING_CHECK=false \
         FORCE_GCC= GNU_TOOLS_DIR="$VITASDK" \
         CPP_DEF_FLAGS="$CPP_DEF_FLAGS_TARGET" \
         -j"$(nproc)" _$FLAVOR || true   # final exe link fails on crt0: expected

    # v04.67: assemble the interpreter explicitly. It is not produced by the make above on a clean tree:
    # the loop generator's own progress is blocked by the host link (which fails on this build for an
    # unrelated reason - the `|| true` above is there precisely because that link is expected to fail),
    # so the target never gets as far as this rule. The .s is seeded from the loop generator output at the
    # top of this function, so assembling it here is the same thing the make rule would have done.
    local ISRC="target/$FLAVOR/Interpreter_arm.s"
    local IOBJ="target/$FLAVOR/Interpreter_arm.o"
    if [ -s "$ISRC" ]; then
        $AS -march=armv7-a -mcpu=cortex-a9 -mfpu=vfpv3 -mfloat-abi=hard \
            -o "$IOBJ" "$ISRC" || die "cannot assemble $ISRC"
        echo "   Interpreter_arm.o assembled from the regenerated .s ($(wc -c < "$IOBJ") bytes)"
    fi

    local n; n=$(ls target/$FLAVOR/*.o 2>/dev/null | wc -l)
    [ "$n" -ge 30 ] || die "only $n objects produced (expect ~31)"
    echo "== $n ARM objects OK =="
}
pack_lib() {
    echo "== repack $L =="
    [ -f $L ] || die "library not found"
    cp $L $L.bak

    # v04.63: `ar r` only replaces/adds members, it never removes them, so a member that used to be packed
    # (e.g. loopgen_host_stubs.o, which the loop-generator link needs but the deliverable must not contain -
    # it defines an empty crumb_printf that would win over vita-port's real one) would survive forever via
    # $L.bak. Drop the excluded ones first so the repack below is idempotent.
    for m in $(ar t $L 2>/dev/null); do
        echo "$m" | grep -qE "^($EXCLUDE)$" && $AR d $L "$m" 2>/dev/null
    done

    # 2026-09-03: NEVER repack from the old KNOWN_GOOD baseline anymore.
    # That re-seeds 20 old-generation members and only the replaced ones get
    # updated -> mixed-generation library -> fillInStackTrace crash. All
    # members that exist in target/$FLAVOR are replaced below, in one pass,
    # so the whole library is one compile generation.
    echo "   (full-generation repack: every matching member replaced)"

    cd $BD/target/$FLAVOR
    local m
    for m in *.o; do
        echo "$m" | grep -qE "^($EXCLUDE)$" && continue
        $AR r $L "$m" || die "ar r $m"
    done

    # Interpreter_arm.o must come from the OLD library: the regenerated .s
    # lost the jvm_f2i/jvm_d2i float stubs (GP table + fast globals only).
    # NOTE: once the regenerated interpreter gains working jvm_f2i/jvm_d2i,
    # remove this and use the fresh member instead.
    # 2026-10-25: a FULL regeneration (loopgen -generateoptimized +GenerateGNUCode) is byte-identical to the
    # frozen .s and keeps jvm_f2i/jvm_d2i; only +GenerateGPTableOnly drops them. Extracting from the old library
    # is a shortcut, not a necessity.
    # SAFETY: after packing, verify the library has EXACTLY ONE definition
    #   arm-vita-eabi-nm $L | grep jvm_fast_globals   -> single "D" line
    # and zero C-interpreter symbols (g_jpc/g_jsp/interpreter_dispatch_table).
    # v03.11: all intermediate files live in a private mktemp dir that is removed on exit. The old fixed /tmp names
    # were silently reused when a stale same-name file was left behind by an earlier (or another session's) run.
    local W; W=$(mktemp -d "${TMPDIR:-/tmp}/pack_lib.XXXXXX") || die "mktemp failed"
    trap "rm -rf '$W'" EXIT      # double quotes: expand W NOW (it is a function-local, gone when EXIT fires)
    mkdir -p "$W/patched"
    # v04.67: the regenerated interpreter is now usable, so prefer it over the frozen copy.
    # The reason it used to be pinned: loopgen emitted VFPv2 mnemonics (fmsr/fmrs/fmdrr/fmrrd/
    # fmstat/fldmfds/fstmfds) and the Vita SDK assembler rejects those under -mfpu=vfpv3. Disassembler_arm.cpp
    # now prints the VFPv3 spellings (vmov/vmsr/vmrs/vldmia/vstmdb/vpush/vpop/vldr/vstr), which are the same
    # encodings - verified by disassembling both objects and diffing: the instruction words match at matching
    # addresses, and patch_interp.sh produces a member of exactly the same size from either input.
    # Fall back to the library backup only if the assembled object is missing (e.g. an incremental build where
    # the interpreter step did not run).
    local IREGEN="$BD/target/$FLAVOR/Interpreter_arm.o"   # absolute: this function cd's into that dir
    if [ -s "$IREGEN" ]; then
        cp "$IREGEN" "$W/Interpreter_arm.o" || die "cannot copy regenerated Interpreter_arm.o"
        echo "   Interpreter_arm.o: using the regenerated object ($(wc -c < "$W/Interpreter_arm.o") bytes)"
    else
        die "regenerated Interpreter_arm.o missing; refusing a potentially incompatible backup"
    fi
    # v03.11: FP-ABI overlay.  The interpreter calls the jvm_* FP helpers with integer registers while the helpers
    # are hard-float C, and its integer-protocol jvm_d2i/jvm_f2i also answered the C++ callers (sin/cos/tan kernels).
    # patch_interp.sh renames the interpreter's references to *_isoft adapters, merges
    # src/vm/os/vita/vita_fp_overlay.S into the member and defines hard-float jvm_d2i/jvm_f2i.  Idempotent.
    # Details: the header of vita_fp_overlay.S, PROJECT_MEMORY "v03.11".
    bash "$CLDC/src/vm/os/vita/patch_interp.sh" "$W/Interpreter_arm.o" "$W/patched/Interpreter_arm.o" \
        || die "patch_interp.sh failed"
    # ar takes the member name from the file's basename, so run it inside the dir that holds the patched member
    ( cd "$W/patched" && $AR r $L Interpreter_arm.o ) || die "ar r Interpreter_arm.o"

    # v03.48: KNI natives that return float/double (Float.intBitsToFloat / Double.longBitsToDouble) answered in s0/d0 while
    # the interpreter reads r0 / r0:r1 (log143: every M3gReader.f32() was 0x813f3258).  Rename the C bodies and add
    # vita_kni_fp_overlay.S as its own member.  Idempotent.  Details: header of vita_kni_fp_overlay.S.
    bash "$CLDC/src/vm/os/vita/patch_kni_fp.sh" "$L" || die "patch_kni_fp.sh failed"

    # v04.66: the JIT calls the C FP helpers with integer registers while those helpers are hard-float.
    # vita_fp_jit_adapters.S bridges the two; it goes in as its own archive member because Obj_Files is
    # reset by the generated Dependencies file, so the cfg cannot add a target object. Idempotent.
    # Details: header of vita_fp_jit_adapters.S and the block comment in CodeGenerator_arm.cpp.
    bash "$CLDC/src/vm/os/vita/patch_jit_fp.sh" "$L" || die "patch_jit_fp.sh failed"

    # ar chains fail silently - verify members are non-empty
    local sz; sz=$($AR p $L Interpreter_arm.o 2>/dev/null | wc -c)
    [ "$sz" -gt 1000 ] || die "Interpreter_arm.o member is empty ($sz bytes)"

    # 2026-09-04: hard guards against the double-definition regression.
    # 2026-09-14: "|| true" is load-bearing.  "grep -c" exits 1 when it
    # matches nothing, so under "set -e" the ccount assignment aborted the
    # script *after* a perfectly good repack (exit 1, no message) and the
    # library looked half-built.  Guard the counters, not the script.
    local dcount; dcount=$("$VITASDK/bin/arm-vita-eabi-nm" $L 2>/dev/null | grep -c " D jvm_fast_globals" || true)
    [ "$dcount" -eq 1 ] || die "jvm_fast_globals: expected exactly 1 D definition, got $dcount"
    local ccount; ccount=$("$VITASDK/bin/arm-vita-eabi-nm" $L 2>/dev/null |
        awk '$3 ~ /^(g_jpc|g_jsp|interpreter_dispatch_table)$/' | wc -l)
    [ "$ccount" -eq 0 ] || die "C-interpreter symbols leaked into library ($ccount)"

    # v03.11: FP overlay check at LIBRARY level (patch_interp.sh already checked the member): every symbol the overlay
    # defines must appear exactly once in the whole archive, otherwise the link silently picks one of several.
    local s n
    for s in jvm_d2i jvm_f2i \
             $(for h in dadd dsub dmul ddiv drem fadd fsub fmul fdiv frem dcmpl dcmpg fcmpl fcmpg sin cos tan sqrt \
                        ceil floor i2d i2f f2d d2f l2d l2f f2l d2l d2i f2i; do echo jvm_${h}_isoft; done); do
        n=$("$VITASDK/bin/arm-vita-eabi-nm" $L 2>/dev/null | grep -c " T $s\$" || true)
        [ "$n" -eq 1 ] || die "FP overlay: $s defined $n times in $L (expected exactly 1)"
    done

    local cnt; cnt=$($AR t $L | wc -l)
    echo "== library packed: $cnt members =="
}

case "${1:-build}" in
    tools) build_tools ;;
    clean) rm -rf $BD/target; echo "target objects removed" ;;
    build)
        build_target
        pack_lib
        echo ""
        echo "Next: cd vita-port && git commit ... && cmake --build build -j8"
        echo "(commit BEFORE building so the version string matches)"
        ;;
    *) echo "usage: $0 [build|tools|clean]"; exit 1 ;;
esac
