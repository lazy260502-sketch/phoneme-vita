/*
 * loopgen_host_stubs.c - host-side stubs so the loop generator can link (v04.59).
 *
 * WHY THIS EXISTS
 * The loop generator (build/vita_arm/loopgen/app/loopgen) runs on the HOST and links every CLDC object, so it needs
 * every symbol the VM objects reference. Two kinds are missing here and neither is a loopgen bug:
 *
 *   1. The assembled runtime stubs. `fast_memclear`, `shared_entry` and `current_thread_to_primordial_fast` are
 *      global labels emitted by cpu/arm/SharedStubs_arm.cpp and cpu/arm/InterpreterStubs_arm.cpp via bind_global().
 *      They are ARM code generated at build time, so a 32-bit x86 host build has nothing to provide them. On the
 *      target they come from the real interpreter; here they only have to exist so the linker is satisfied.
 *   2. The port layer. `vita_splash_*`, `crumb_printf`, `_current_thread` are implemented in vita-port/src for the
 *      Vita build; the host tool has no screen, no crumb log and no threads, and never runs any of this code.
 *
 * WHY THIS IS SAFE
 * loopgen only generates code, it never executes the VM: it walks the class files in cldc_classes.zip and writes
 * Interpreter_arm.s. None of the symbols below is called during generation, and the ones that are ARM code (item 1)
 * cannot be expressed on the host at all - the generated .s is produced from the generator's data tables, not by
 * running the stubs. Providing them lets the link finish so the .s can be emitted.
 *
 * These are abort() stubs on purpose: if the host ever DOES call one, the build must fail loudly instead of
 * silently producing an interpreter from a half-working tool.
 *
 * Wired in by phoneme-cldc/build/vita_arm/vita_arm.cfg (LoopGen branch, LINK_FLAGS); never part of the target.
 */

#include <stdio.h>
#include <stdlib.h>

#define HOST_STUB(name)                                                     \
    do {                                                                    \
        fprintf(stderr, "loopgen host stub called: %s\n", name);            \
        abort();                                                            \
    } while (0)

/* --- 1. assembled ARM runtime stubs (bind_global labels) --- */
void fast_memclear(void *start, int length) {
    (void)start; (void)length;
    HOST_STUB("fast_memclear");
}

void shared_entry(void) {
    HOST_STUB("shared_entry");
}

void current_thread_to_primordial_fast(void) {
    HOST_STUB("current_thread_to_primordial_fast");
}

void current_thread_to_primordial(void) {
    HOST_STUB("current_thread_to_primordial");
}

/* --- 2. port layer (vita-port/src on the target) --- */
void crumb_printf(const char *fmt, ...) {
    (void)fmt;   /* the host tool has no crumb log; generation does not log through it */
}

/* Splash: vita-port/src/vita_splash.c drives a boot animation through these (see vita-port/src/vita_splash.h). */
void vita_splash_stage(const char *stage) {
    (void)stage;
}
void vita_splash_entries(int entries) {
    (void)entries;
}
void vita_splash_tick(void) {
}
void vita_splash_preload_done(void) {
}

/* _current_thread is deliberately NOT defined here: nothing in the CLDC objects references it (checked with
 * grep over phoneme-cldc/src/vm); it only appears in vita-port's own sources, which the host tool does not compile.
 * If a future object starts needing it, the link error will name it and it can be added then. */
