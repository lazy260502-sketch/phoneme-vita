/*
 * NativeCallTest - measures how expensive a NATIVE method call is under the
 * interpreter versus under the JIT. Built to settle one question:
 *
 *   Why does log196 show "per-submesh bookkeeping" costing ~77 ms under the JIT
 *   but ~1 ms under the interpreter (same logfile, same title, same heap)?
 *
 * Background: Renderer.drawMesh() reads System.currentTimeMillis() eight times
 * per submesh plus once inside every ptAdd(). Those calls are native
 * (Natives.cpp:758 Java_java_lang_System_currentTimeMillis -> Os::java_time_millis).
 * If a Java->VM->native transition is cheaply inlined by the interpreter but
 * expanded into a slow path by the ARM JIT, then the timing instrumentation is
 * itself the thing being measured - and every MIDlet that calls a native method
 * in a loop (RMS, audio, graphics handles) would suffer under jit=2.
 *
 * WHAT IS MEASURED
 *   1. a tight empty loop                 -> loop overhead baseline
 *   2. the same loop calling currentTimeMillis() -> per-call native cost
 *   3. the same loop calling Math.abs(int) -> cost of a Java static call
 *   4. the same loop calling a local static that itself calls a native
 *      (mirrors ptAdd(): one extra Java frame between loop and native)
 *   5. the same loop touching a static long[] (mirrors ptMs[k] += ...)
 *
 * Each case is run twice: once cold, once after a warm-up, so the JIT has had a
 * chance to compile the loop. Results go to System.out (vm_output.log) in a
 * fixed "NATIVE order=... " line the analysis script can parse.
 *
 * HOW TO RUN
 *   Put the jar on the device (or use the launcher's jar picker) and start
 *   NativeCallTest. Run the whole thing twice:
 *     launch.cfg  jit=0   -> baseline        (interpreter)
 *     launch.cfg  jit=2   -> measurement     (JIT)
 *   then compare the two "NATIVE" lines. The loops are identical, so the ratio
 *   of case2/case1 in each run is the per-native-call cost in that mode.
 *
 * Everything here is LLONG arithmetic and array access - no floating point -
 * because the ARM JIT's double/float handling is a separate open question
 * (PROJECT_MEMORY, log191) and must not contaminate this measurement.
 */
import javax.microedition.midlet.MIDlet;
import javax.microedition.lcdui.*;

public class NativeCallTest extends MIDlet implements Runnable {

    /** Iteration count. Large enough that a 1 ms clock can resolve the total,
     *  small enough that a slow native path still finishes in seconds:
     *  200k calls * even 10 us/call = 2 s. */
    private static final int N = 200000;

    /** Scratch for case 5, sized so the index does not fall out of cache. */
    private static final long[] acc = new long[64];

    private volatile boolean running = true;
    private Display display;
    private Form form;

    public void startApp() {
        display = Display.getDisplay(this);
        form = new Form("NativeCallTest");
        display.setCurrent(form);
        new Thread(this).start();
    }

    public void pauseApp() { }
    public void destroyApp(boolean unconditional) { running = false; }

    public void run() {
        try {
            /* Warm-up: give the JIT something to chew on so the measured loops
             * are compiled rather than interpreted on first entry. Uses the
             * same shapes as the real cases. */
            warmUp();
            Thread.sleep(300);

            /* ---- case 1: empty loop ------------------------------------- */
            long t0 = System.currentTimeMillis();
            int s1 = 0;
            for (int i = 0; i < N; i++) {
                s1 += i;
            }
            long d1 = System.currentTimeMillis() - t0;

            /* ---- case 2: currentTimeMillis() per iteration -------------- */
            t0 = System.currentTimeMillis();
            long s2 = 0;
            for (int i = 0; i < N; i++) {
                s2 += System.currentTimeMillis();
            }
            long d2 = System.currentTimeMillis() - t0;

            /* ---- case 3: plain Java static call per iteration ----------- */
            t0 = System.currentTimeMillis();
            int s3 = 0;
            for (int i = 0; i < N; i++) {
                s3 += absInt(i - (N >> 1));
            }
            long d3 = System.currentTimeMillis() - t0;

            /* ---- case 4: Java frame -> native (mirrors ptAdd) ----------- */
            t0 = System.currentTimeMillis();
            long s4 = 0;
            for (int i = 0; i < N; i++) {
                s4 += nativeViaHelper();
            }
            long d4 = System.currentTimeMillis() - t0;

            /* ---- case 5: static long[] accumulate (mirrors ptMs[k]+=) --- */
            t0 = System.currentTimeMillis();
            long s5 = 0;
            for (int i = 0; i < N; i++) {
                addTo(3, i);
                s5 += acc[3];
            }
            long d5 = System.currentTimeMillis() - t0;

            /* ---- case 6: the actual ptAdd() body, per iteration --------- */
            t0 = System.currentTimeMillis();
            long s6 = 0;
            for (int i = 0; i < N; i++) {
                ptAddLike(5, i);
                s6 += ptMsLike[5];
            }
            long d6 = System.currentTimeMillis() - t0;

            /* Consume the sums so the loops cannot be optimised away, and so
             * the report shows they produced the same values everywhere. */
            long chk = (s1 & 0xffffffL) ^ (s2 & 0xffffffL) ^ (s3 & 0xffffffL)
                     ^ (s4 & 0xffffffL) ^ (s5 & 0xffffffL) ^ (s6 & 0xffffffL);

            String line = "NATIVE n=" + N
                + " loop=" + d1
                + " ctm=" + d2
                + " staticcall=" + d3
                + " helperNative=" + d4
                + " arrayAcc=" + d5
                + " ptAddLike=" + d6
                + " chk=" + chk;
            System.out.println(line);
            form.append(line);
            form.append("done - see vm_output.log");
        } catch (Throwable t) {
            System.out.println("NATIVE FAILED " + t);
            form.append("FAILED " + t);
        }
    }

    /* ---- helpers: deliberately shaped like the real hot code ---------- */

    private static int absInt(int v) {
        return v < 0 ? -v : v;
    }

    /** One extra Java frame between the loop and the native call, exactly the
     *  shape of ptAdd() -> System.currentTimeMillis(). */
    private static long nativeViaHelper() {
        return System.currentTimeMillis();
    }

    private static void addTo(int k, long v) {
        acc[k] += v;
    }

    /* ---- mirror of Renderer.ptAdd / ptMs ------------------------------ */

    private static final long[] ptMsLike = new long[26];

    private static void ptAddLike(int k, long t0) {
        ptMsLike[k] += System.currentTimeMillis() - t0;
    }

    /* ---- warm-up: run every shape a few thousand times ---------------- */

    private static void warmUp() {
        long sink = 0;
        for (int r = 0; r < 2000; r++) {
            sink += System.currentTimeMillis();
            sink += nativeViaHelper();
            sink += absInt(r);
            addTo(1, r);
            ptAddLike(2, r);
        }
        if (sink == 0x7fffffffffffffffL) {
            System.out.println("NATIVE warmup sink overflow");
        }
    }
}
