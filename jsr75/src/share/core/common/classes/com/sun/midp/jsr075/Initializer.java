/*
 * JSR 75 initializer for the PS Vita port.
 *
 * Vita-local subsystem, original implementation.
 *
 * No-op by design: the JSR 75 registry (FileSystemRegistryImpl) builds
 * its root list lazily on first use, because the optional-volume probe
 * is a native call that must not run during class initialisation (the
 * ROMizer links these classes at build time). So there is nothing to do
 * at init()/cleanup() time.
 */
package com.sun.midp.jsr075;

/**
 * JSR 75 subsystem initializer.
 */
public class Initializer {
    /**
     * No-op: roots are probed lazily by FileSystemRegistryImpl.
     */
    public static void init() {
    }

    /**
     * No-op.
     */
    public static void cleanup() {
    }
}
