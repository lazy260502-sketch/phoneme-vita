/*
 * vita_gl3d.c - vitaGL offscreen 3D backend (see vita_gl3d.h)
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>

#include <vitaGL.h>
#include <vitashark.h>

#include "vita_gl3d.h"
#include "vita_gxm.h"
#include "vita_crumb.h"

/* RAM pool for vitaGL; vglInit() would take all free user memory instead. */
#define GL3D_RAM_POOL   (24 * 1024 * 1024)
#define GL3D_CDRAM_POOL (24 * 1024 * 1024)

static int g_active = 0;
static int g_vgl_started = 0; /* vglInit ran, so vitaGL owns GXM */
static int g_w = 0, g_h = 0;
/* v04.71/74: the rectangle M3G is drawing into, in top-left coordinates.
 * Declared up here because vita_gl3d_begin() (and present(), further down)
 * both need it; the long explanation is next to vita_gl3d_set_scissor(). */
static int g_vp_x = 0, g_vp_y = 0, g_vp_w = 0, g_vp_h = 0;
/* 0 = the title never called setViewport. */
static int g_vp_seen = 0;
/* v04.82: set by the first vita_gl3d_clear() of a frame, cleared by present().
 * A frame may contain several viewports and each one clears; only the first
 * clear may wipe the whole surface (see vita_gl3d_clear). */
static int g_frame_cleared = 0;
static GLuint g_fbo = 0, g_tex = 0, g_depth = 0;
static uint8_t *g_rb = NULL; /* readback buffer, bottom-up RGBA */

/* v03.42: v03.38/v03.39 tracked the scissor rectangle here so present() could
 * read back only that part. Reverted - see vita_gl3d_present(): it saved
 * nothing measurable and left the rest of the frame buffer undefined, which
 * made the present probe report garbage. */


/* v03.05: texture slots are 1-based handles, 0 = "no texture". */
#define GL3D_MAX_TEXTURES 64
static GLuint g_tex_slot[GL3D_MAX_TEXTURES];
static int g_tex_slot_used[GL3D_MAX_TEXTURES];
static int g_tex_bound = 0;
static signed char g_tex_nearest[GL3D_MAX_TEXTURES];   /* v04.29: 1 when the slot's texture was switched to GL_NEAREST */
static signed char g_tex_clamp[GL3D_MAX_TEXTURES];     /* v04.35: bit0 = wrap S clamped, bit1 = wrap T clamped */
/* v04.61: 1 when the slot's texture had to be padded up to a power of two.
 * GLES1 only defines REPEAT sampling for POT textures; see
 * vita_gl3d_texture_create() for what the padding contains. */
static signed char g_tex_npot[GL3D_MAX_TEXTURES];
/* v04.83: UV multiplier per slot, always <= 1. A texture padded from w x h to
 * pw x ph holds the original image TILED into the pad area, so a UV of u is
 * no longer the texel u*w of the original: it lands on u*pw. Multiplying by
 * w/pw restores it exactly (u*pw*w/pw = u*w), which is also correct for a
 * mesh that tiles, because REPEAT then continues from the same texel.
 *
 * v04.62 padded the image but left the UVs alone, so every surface sampled
 * across the pad - i.e. showed a second copy of the image. Measured on
 * log206: the frame repeated vertically with a 215 px period, and
 * (90/128) * 180 * 1.7 = 215.2 for the 120x90 -> 128x128 floor texture.
 * log196 predates the padding, which is why it was the last good build. */
static float g_tex_us[GL3D_MAX_TEXTURES];
static float g_tex_vs[GL3D_MAX_TEXTURES];
/* slot whose UV multiplier is currently loaded into GL_TEXTURE matrix,
 * -1 when that matrix is the identity. */
static int g_tex_mat_slot = -1;
/* v04.70: how many distinct texture bindings the "gl3d draw#" diagnostic has
 * reported, and which texture ids it has already reported (indexed by id). */
static int g_dbg_draw = 0;
static unsigned char g_dbg_seen[GL3D_MAX_TEXTURES];

/* v04.73: BACKEND PHASE TIMING, BUDGETED.
 *
 * The Java side reports per-phase totals ("ptime", "prate"), but it can only
 * see the boundaries it wraps. Everything inside one drawMesh() call - the
 * upload of positions/colours/texcoords, the GL state churn, the actual
 * glDrawArrays and any driver-side stall - shows up there as one number.
 * log201 measured `drawMesh=751 ms` over 61 submeshes with `preDraw=261 ms` and
 * could not say which half was the driver, so this times the backend itself.
 *
 * Same budget model as the Java probes: the first GL3D_TBUDGET_WINDOWS reporting
 * windows are measured, then it switches off for good. An always-on timer inside
 * the draw loop would be the very thing being measured - sceKernelGetProcessTime
 * costs about 57 us here (measured with NativeCallTest), so two reads per draw
 * across 61 submeshes is already 7 ms/frame.
 *
 * Costs nothing when off: a single int compare per entry. */
#define GL3D_TBUDGET_WINDOWS 6
static int  g_t_budget = GL3D_TBUDGET_WINDOWS;
static int  g_t_frames = 0;
static unsigned long long g_t_draw = 0;    /* us inside glDrawArrays       */
static int  g_t_ndraw = 0;
static struct {
    unsigned long long readback, diff, copy, report, frame_stats;
    unsigned long long diff_fmt, diff_io, diff_io_max;
} g_t_present;

static int gl3d_time_on(void) {
    return g_t_budget > 0;
}

/* IEEE bit pattern of a float, so a diagnostic can print a texcoord without
 * going anywhere near Float.toString / printf %f on the target. */
static unsigned hxbits(float f) {
    union { float f; unsigned u; } v;
    v.f = f;
    return v.u;
}
/* v04.70: the ONE texenv mode currently programmed into GLES1.
 *
 * -1 = not programmed yet, so the first request always goes through.
 * This deliberately is not an array: GL_TEXTURE_ENV belongs to the active
 * texture unit, not to the texture object, and only unit 0 is used. See the
 * long note above vita_gl3d_texture_env for the regression a per-slot cache
 * caused (log197: "top and bottom of the model use the same texture"). */
static signed char g_tex_env_unit0 = -1;
/* v04.41: last fog state pushed to GL (mode,color,near,far,density). A scene
 * usually has one fog, so this turns "per submesh" into two GL calls total. */
static int g_fog_last[5] = { -1, -1, -1, -1, -1 };

#define GL3D_DIFF_SAMPLES 900
static unsigned char *g_diff_prev = NULL;
static int  g_diff_prev_ok = 0;
static int  g_diff_budget = GL3D_DIFF_SAMPLES;
static int  g_diff_frames = 0;
/* v04.98: scan the WHOLE gameplay viewport by default.
 *
 * The old default was [85,150)x[170,190), chosen from log207's screenshot to
 * sit on the table edge. log213 then reported 296 samples that never changed
 * in that box while the user still saw the edge flicker - i.e. the box did not
 * contain the artefact any more (camera/room moved between builds). A 1300-px
 * window cannot find something it does not cover, and re-guessing coordinates
 * every round is exactly the failure mode this probe is meant to end.
 *
 * Scanning all 240x180 costs one memcmp per viewport pixel per frame, which is
 * what the probe already did before it was narrowed. m3gdiffbox= still
 * overrides it when a specific rectangle is wanted. */
static int  g_diff_bx0 = 0, g_diff_by0 = 40, g_diff_bx1 = 240, g_diff_by1 = 220;
static int  g_diff_px = -1, g_diff_py = -1;
static int  g_diff_cfg_done = 0;
#define GL3D_DIFF_BATCH_FRAMES 20
#define GL3D_DIFF_LINE_SIZE 256
static char g_diff_log[GL3D_DIFF_BATCH_FRAMES * 5 * GL3D_DIFF_LINE_SIZE];
static int g_diff_log_len;
static int g_diff_batch = 1;
static int g_diff_timed;
#define GL3D_DIFF_DRAW_SLOTS 6
static struct Gl3dDiffDraws {
    unsigned count;
    unsigned long long timestamp;
    struct {
        int slot, vertices;
    } draw[GL3D_DIFF_DRAW_SLOTS];
} g_diff_draws, g_diff_previous_draws;
static unsigned g_diff_draw_events;

/* v04.92 TEXTURE CHURN PROBE.
 *
 * Why: log209's table edge flipped completely (1300/1300 pixels) at two
 * instants, and BOTH were preceded by a ~2.9 s gap and by two fresh nv=6
 * quad draws bound to brand-new texture ids (12/13, then 14/15). Two
 * 120x90 fmt=99 instances with different distinct counts (863 / 878) show
 * the title does not reuse its wall texture, it builds a new one. So the
 * question is no longer "does the image change" - it does - but "what does
 * the build do during those ~2.9 s".
 *
 * This records every create/free with the same monotonic clock the frame
 * probe prints, so the two logs interleave in one timeline:
 *   gl3d tex create id=N WxH ms=... t=...
 *   gl3d tex free   id=N      t=...
 *
 * Bounded by GL3D_TEXTURE_PROBE_LINES so a title that streams textures
 * cannot flood the 256-byte crumb buffer. It also keeps a running count of
 * how many slots exist, which tells "create without free" (leak / churn)
 * apart from "balanced rebuild". */
#define GL3D_TEXTURE_PROBE_LINES 64
static int g_tex_probe_left = GL3D_TEXTURE_PROBE_LINES;
static int g_tex_live = 0;

/* Milliseconds since the first texture event, matching the frame probe's
 * microsecond clock so both can be put on one axis. */
static unsigned long long g_tex_t0 = 0;

static void gl3d_tex_probe(unsigned long long now_us, const char *what,
                           int id, int w, int h, unsigned long long us) {
    if (g_tex_t0 == 0) {
        g_tex_t0 = now_us;
    }
    if (g_tex_probe_left <= 0) {
        return;
    }
    g_tex_probe_left--;
    if (w > 0) {
        crumb_printf("gl3d tex %s id=%d %dx%d ms=%llu live=%d t=%llu.%03llu",
                     what, id, w, h, us / 1000ULL, g_tex_live,
                     (now_us - g_tex_t0) / 1000000ULL,
                     ((now_us - g_tex_t0) / 1000ULL) % 1000ULL);
    } else {
        crumb_printf("gl3d tex %s id=%d live=%d t=%llu.%03llu", what, id,
                     g_tex_live, (now_us - g_tex_t0) / 1000000ULL,
                     ((now_us - g_tex_t0) / 1000ULL) % 1000ULL);
    }
    if (g_tex_probe_left == 0) {
        crumb_printf("gl3d tex: probe budget spent (live=%d)", g_tex_live);
    }
}

/* v04.87: read the probe window from defaults.cfg so a single real-hardware run
 * can be aimed at the exact feature under investigation instead of always
 * measuring the whole surface.
 *
 *   m3gdiff=0                 turn the probe off (it is ON by default)
 *   m3gdiffbox=x0,y0,x1,y1    count inside this rectangle, in the same
 *                             top-left 240x320 space as setViewport (so the
 *                             numbers match the "viewport" lines in the log)
 *   m3gdiffpx=x,y             log this pixel's RGBA at each sampled present
 *
 * Deliberately ONE line per key: the whole file is 512 bytes and several other
 * switches already live there, so a multi-line block would push them out. */
static void gl3d_diff_read_cfg(void) {
    char buf[512];
    SceUID fd;
    const char *p;
    int n;

    g_diff_cfg_done = 1;
    fd = sceIoOpen("ux0:/data/J2ME00001/defaults.cfg", SCE_O_RDONLY, 0);
    if (fd < 0) {
        return;
    }
    n = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (n <= 0) {
        return;
    }
    buf[n] = '\0';

    for (p = buf; (p = strstr(p, "m3gdiffbatch=")) != NULL; p += 13) {
        if (p == buf || p[-1] == '\n') {
            g_diff_batch = p[13] != '0';
            break;
        }
    }

    /* off switch */
    for (p = buf; (p = strstr(p, "m3gdiff=")) != NULL; p += 8) {
        if (p == buf || p[-1] == '\n') {
            if (p[8] == '0') {
                g_diff_budget = 0;
            }
            break;
        }
    }
    /* box: x0,y0,x1,y1 */
    for (p = buf; (p = strstr(p, "m3gdiffbox=")) != NULL; p += 11) {
        if (p == buf || p[-1] == '\n') {
            int v[4], i;
            const char *q = p + 11;
            for (i = 0; i < 4; i++) {
                int sign = 1, val = 0, any = 0;
                while (*q == ' ') q++;
                if (*q == '-') { sign = -1; q++; }
                while (*q >= '0' && *q <= '9') {
                    val = val * 10 + (*q - '0');
                    q++;
                    any = 1;
                }
                v[i] = sign * val;
                if (!any) break;
                if (*q == ',') q++;
            }
            if (i == 4) {
                g_diff_bx0 = v[0]; g_diff_by0 = v[1];
                g_diff_bx1 = v[2]; g_diff_by1 = v[3];
            }
            break;
        }
    }
    /* single pixel: x,y */
    for (p = buf; (p = strstr(p, "m3gdiffpx=")) != NULL; p += 10) {
        if (p == buf || p[-1] == '\n') {
            int v[2], i;
            const char *q = p + 10;
            for (i = 0; i < 2; i++) {
                int sign = 1, val = 0, any = 0;
                while (*q == ' ') q++;
                if (*q == '-') { sign = -1; q++; }
                while (*q >= '0' && *q <= '9') {
                    val = val * 10 + (*q - '0');
                    q++;
                    any = 1;
                }
                v[i] = sign * val;
                if (!any) break;
                if (*q == ',') q++;
            }
            if (i == 2) {
                g_diff_px = v[0]; g_diff_py = v[1];
            }
            break;
        }
    }
}

int vita_gl3d_active(void) {
    return g_vgl_started;
}

/* Only meaningful in an UNSAFE build: the safe sandbox hides ur0:data. */
static int gl3d_shacc_visible(void) {
    static const char *paths[] = {
        "ur0:data/libshacccg.suprx",
        "ur0:data/external/libshacccg.suprx",
    };
    unsigned i;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        SceUID fd = sceIoOpen(paths[i], SCE_O_RDONLY, 0);
        if (fd >= 0) {
            sceIoClose(fd);
            return 1;
        }
    }
    return 0;
}

int vita_gl3d_init(int w, int h) {
    if (g_active) {
        return GL3D_OK;
    }
    if (vita_gxm_is_initialized()) {
        crumb_printf("gl3d: GXM already owned by IME path");
        return GL3D_ERR_GXM_BUSY;
    }

    /* Bail out before vglInit: once it runs, vitaGL owns GXM and the system
     * keyboard is gone, which a software fallback must not pay for. */
    if (!gl3d_shacc_visible()) {
        crumb_printf("gl3d: libshacccg.suprx not found under ur0:data");
        return GL3D_ERR_NO_SHACC;
    }

    /* Return value is "resolution was clamped", not success; success is
     * judged by the FBO check below. */
    g_vgl_started = 1;
    {
        GLboolean clamped = vglInitWithCustomSizes(0, 960, 544, GL3D_RAM_POOL,
                                GL3D_CDRAM_POOL, 0, 0, SCE_GXM_MULTISAMPLE_NONE);
        crumb_printf("gl3d: vglInit returned %d", (int)clamped);
    }
    /* vitaGL tries the default path then ur0:data/external; shark_init is a
     * no-op returning 0 once loaded, so this only reports the failure code. */
    {
        int src = shark_init("ur0:data/external/libshacccg.suprx");
        if (src < 0) {
            crumb_printf("gl3d: shacccg load failed rc=0x%08x", (unsigned)src);
            return GL3D_ERR_NO_SHACC;
        }
    }

    g_w = w;
    g_h = h;
    g_rb = (uint8_t *)malloc((size_t)w * h * 4);
    if (!g_rb) {
        return GL3D_ERR_INIT;
    }

    glGenTextures(1, &g_tex);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glGenRenderbuffers(1, &g_depth);
    glBindRenderbuffer(GL_RENDERBUFFER, g_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, w, h);
    glGenFramebuffers(1, &g_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, g_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, g_depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        crumb_printf("gl3d: FBO incomplete");
        return GL3D_ERR_INIT;
    }

    g_active = 1;

    /* v03.32: depth testing was NEVER enabled anywhere in this file, so every
     * triangle was drawn in submission order with no z rejection at all. That
     * is wrong for a depth-buffered scene graph (the FBO has a depth
     * attachment, and M3G's CompositingMode exposes depthTest/depthWrite), and
     * it also means translucent geometry (which Renderer submits with blending
     * on and expects not to write depth) was simply painted over the opaque
     * geometry behind it.
     * Enable it here, once, with the standard func; the per-draw state
     * (blend on/off) still comes from v3d_set_state(). Depth writes stay on
     * for opaque draws - the software backend uses the same rule. */
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glClearDepthf(1.0f);

    crumb_printf("gl3d: ready %dx%d", w, h);
    return GL3D_OK;
}

void vita_gl3d_begin(void) {
    if (!g_active) {
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    /* v04.75: the GL viewport MUST stay the whole surface.
     *
     * v04.74 changed this to follow the M3G viewport and that was wrong -
     * Renderer already maps clip space into the viewport rectangle before
     * handing the MVP to native (see the "Map clip space into the viewport
     * rectangle" block: sx = vpDrawW / vpW, plus a translation, premultiplied
     * into proj). So the geometry arrives here ALREADY squeezed into that band
     * of the full 240x320 surface, and GL has to rasterise over the full
     * surface for it to land there.
     *
     * Setting glViewport to the band applied the same squeeze twice: a
     * 240x140 viewport containing content already scaled to 140/320 of the
     * surface, which is the shrunken 3D window with black borders in log203's
     * screenshot. */
    glViewport(0, 0, g_w, g_h);
}

int vita_gl3d_texture_create(const uint32_t *argb, int w, int h) {
    uint8_t *rgba;
    size_t n, i;
    int slot;
    /* v04.92: clock the whole build. A rebuild of a 120x90 wall texture was
     * suspected of causing the ~2.9 s stalls that bracket the table-edge
     * flip in log209; this is the measurement that confirms or kills it. */
    unsigned long long tx0 = 0;
    if (g_active == 0 || !argb || w <= 0 || h <= 0) {
        return 0;
    }
    if (g_tex_probe_left > 0) {
        tx0 = sceKernelGetProcessTimeWide();
    }
    for (slot = 0; slot < GL3D_MAX_TEXTURES; slot++) {
        if (!g_tex_slot_used[slot]) {
            break;
        }
    }
    if (slot == GL3D_MAX_TEXTURES) {
        return 0;
    }
    n = (size_t)w * h;
    rgba = (uint8_t *)malloc(n * 4);
    if (!rgba) {
        return 0;
    }
    /* Java int[] is 0xAARRGGBB; GL wants R,G,B,A bytes. */
    for (i = 0; i < n; i++) {
        uint32_t v = argb[i];
        rgba[i * 4 + 0] = (uint8_t)((v >> 16) & 0xFF); /* AARRGGBB -> R */
        rgba[i * 4 + 1] = (uint8_t)((v >> 8) & 0xFF);
        rgba[i * 4 + 2] = (uint8_t)(v & 0xFF);
        rgba[i * 4 + 3] = (uint8_t)((v >> 24) & 0xFF);
    }
    glGenTextures(1, &g_tex_slot[slot]);
    glBindTexture(GL_TEXTURE_2D, g_tex_slot[slot]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    /* v04.61: NPOT textures were being uploaded verbatim with GL_REPEAT.
     *
     * GLES1 (and GLES2 without OES_texture_npot) leaves NPOT sampling
     * undefined for every wrap mode except CLAMP_TO_EDGE, and 18 of the 19
     * PNG resources in 极品飞车 are NPOT (123x88, 51x323, 96x106, 250x189,
     * 78x50, 136x16, 83x44, 166x83, 171x40, 6x70, 240x320 ...). Uploading
     * them with REPEAT is exactly the "贴图不对" symptom: the GPU is free to
     * wrap/mirror arbitrary texels in from the opposite edge, so surfaces come
     * out tiled, smeared or with the wrong sprite in them.
     *
     * Pad instead of clamping: M3G defaults Texture2D.setWrapping() to REPEAT,
     * so forcing CLAMP_TO_EDGE on every NPOT slot would silently change the
     * game's intended tiling. The pad region is filled by TILING the original
     * image, not by leaving it transparent or black.
     *
     * v04.83 CORRECTION: the original version of this comment claimed that
     * "scaling the UVs by w/pw would NOT be equivalent". That was wrong, and
     * leaving the UVs unscaled is exactly what broke the textures from
     * v04.62 onwards: the GPU sampled across the tiled pad area and drew a
     * SECOND copy of the image. The equivalence is exact:
     *   original NPOT + REPEAT at u      -> texel ((u+k) mod 1) * w = (u*w) mod w
     *   padded POT, UV scaled u*w/pw     -> texel (u*pw*w/pw) = u*w
     * Both land on the same texel for every u, including tiled meshes, since
     * the pad holds the same image offset by exactly w. The multiplier is
     * stored in g_tex_us/g_tex_vs and applied through GL_TEXTURE matrix. */
    {
        int pw = 1, ph = 1;
        while (pw < w) pw <<= 1;
        while (ph < h) ph <<= 1;
        if (pw != w || ph != h) {
            uint8_t *padded = (uint8_t *)malloc((size_t)pw * ph * 4);
            if (padded != NULL) {
                int x, y;
                for (y = 0; y < ph; y++) {
                    const uint8_t *src = rgba + (size_t)(y % h) * w * 4;
                    uint8_t *dst = padded + (size_t)y * pw * 4;
                    /* Replicate the row horizontally, whole copies where
                     * they fit, so this is ~pw/w memcpys per row rather than
                     * one per texel. */
                    for (x = 0; x < pw; x += w) {
                        int cw = (pw - x < w) ? (pw - x) : w;
                        memcpy(dst + (size_t)x * 4, src, (size_t)cw * 4);
                    }
                }
                free(rgba);
                rgba = padded;
                g_tex_npot[slot] = 0;   /* now POT: REPEAT is fully defined */
                /* v04.83: remember the ratio the image was enlarged by. The
                 * pad area holds a TILED copy of the image, so sampling must
                 * be scaled back or the surface shows that second copy. */
                g_tex_us[slot] = (float)w / (float)pw;
                g_tex_vs[slot] = (float)h / (float)ph;
                w = pw;
                h = ph;
            } else {
                /* Out of memory: upload unpadded and pin the wrap mode to
                 * CLAMP_TO_EDGE, the only NPOT sampling GLES1 defines. */
                g_tex_npot[slot] = 1;
                g_tex_us[slot] = 1.0f;
                g_tex_vs[slot] = 1.0f;
            }
        } else {
            g_tex_npot[slot] = 0;
            g_tex_us[slot] = 1.0f;
            g_tex_vs[slot] = 1.0f;
        }
    }
    {
        GLint wrap = g_tex_npot[slot] ? GL_CLAMP_TO_EDGE : GL_REPEAT;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
        g_tex_clamp[slot] = g_tex_npot[slot] ? 3 : 0;
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba);
    free(rgba);
    g_tex_slot_used[slot] = 1;
    g_tex_nearest[slot] = 0;
    /* v04.70: no texenv reset here. glTexImage2D and glBindTexture do not
     * touch GL_TEXTURE_ENV (it is unit state, not texture-object state), so
     * uploading a texture cannot invalidate g_tex_env_unit0. The per-slot
     * reset that used to live here was part of the wrong model described in
     * vita_gl3d_texture_env. */
    /* v04.92: report the build cost and the live-slot count. w/h here are the
     * PADDED dimensions, which is what the caller's size became after the
     * NPOT step - that difference matters for a 120x90 wall (up to 128x128). */
    g_tex_live++;
    gl3d_tex_probe(sceKernelGetProcessTimeWide(), "create", slot + 1, w, h,
                   (tx0 != 0) ? (sceKernelGetProcessTimeWide() - tx0) : 0);
    return slot + 1;
}

void vita_gl3d_texture_bind(int handle) {
    if (handle <= 0 || handle > GL3D_MAX_TEXTURES || !g_tex_slot_used[handle - 1]) {
        g_tex_bound = 0;
        glDisable(GL_TEXTURE_2D);
        return;
    }
    g_tex_bound = handle;
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_tex_slot[handle - 1]);
    /* v04.83: apply the pad-area correction for this slot. A texture padded
     * from w x h to pw x ph holds a TILED copy of the image, so texcoords
     * must be scaled by w/pw to sample the original layout instead of the
     * second copy (see where g_tex_us is declared). Doing it through the
     * GL_TEXTURE matrix leaves the Java-side UVs untouched and costs one
     * glScalef per texture CHANGE, not per draw. */
    {
        int slot = handle - 1;
        if (g_tex_mat_slot != slot) {
            glMatrixMode(GL_TEXTURE);
            glLoadIdentity();
            if (g_tex_us[slot] != 1.0f || g_tex_vs[slot] != 1.0f) {
                glScalef(g_tex_us[slot], g_tex_vs[slot], 1.0f);
            }
            glMatrixMode(GL_MODELVIEW);
            g_tex_mat_slot = slot;
        }
    }
}

/* v04.29: set MIN/MAG filter of the texture bound last. Cached per slot so a scene does not re-issue it for every mesh;
 * a texture is created GL_LINEAR, so a slot starts (and starts again when it is reused) at 0. */
void vita_gl3d_texture_filter(int nearest) {
    signed char *cur = g_tex_nearest;
    int slot, want = nearest ? 1 : 0;
    if (!g_active || g_tex_bound <= 0 || g_tex_bound > GL3D_MAX_TEXTURES) {
        return;
    }
    slot = g_tex_bound - 1;
    if (cur[slot] == want) {
        return;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, want ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, want ? GL_NEAREST : GL_LINEAR);
    cur[slot] = (signed char)want;
}

/* v04.35: wrap mode of the bound texture. Cached per slot like the filter,
 * because M3G can flip REPEAT/CLAMP per Appearance and re-issuing the two
 * glTexParameteri calls for every mesh would be pure overhead. */
void vita_gl3d_texture_wrap(int clamp_s, int clamp_t) {
    signed char *cur = g_tex_clamp;
    int slot, want = (clamp_s ? 1 : 0) | (clamp_t ? 2 : 0);

    if (!g_active || g_tex_bound <= 0 || g_tex_bound > GL3D_MAX_TEXTURES) {
        return;
    }
    slot = g_tex_bound - 1;
    /* v04.61: a texture that could not be padded to a power of two must stay
     * on CLAMP_TO_EDGE no matter what the Appearance asks for - REPEAT on an
     * NPOT texture is undefined in GLES1. This is the only case where the
     * game's requested wrap mode is deliberately overridden; padded textures
     * (the normal path) never reach here. */
    if (g_tex_npot[slot]) {
        want = 3;
    }
    if (cur[slot] == want) {
        return;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S,
                    (want & 1) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
                    (want & 2) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    cur[slot] = (signed char)want;
}

/* v04.62: M3G Texture2D.getBlending() -> GLES1 texenv.
 *
 * The renderer never read this value before, so every texture went through
 * GLES1's default GL_MODULATE. That is correct for M3G's own default
 * (FUNC_MODULATE), which is why most scenes looked plausible, but it silently
 * darkened and tinted everything that asked for FUNC_REPLACE.
 *
 * M3G's five modes map onto GLES1 like this (Rs = texture, Rv = shaded vertex
 * colour, both premultiplied by alpha in the combine stages):
 *   FUNC_MODULATE -> Rs * Rv                    -> GL_MODULATE
 *   FUNC_REPLACE  -> Rs                         -> GL_REPLACE
 *   FUNC_ADD      -> Rs + Rv                    -> COMBINE (ADD)
 *   FUNC_SUBTRACT -> Rs - Rv                    -> COMBINE (SUBTRACT)
 *   FUNC_BLEND    -> (1-Rv)*Rs + Rv*blendColour -> COMBINE (INTERPOLATE),
 *                    approximate: blendColour is a material uniform that
 *                    GLES1's texenv cannot read, so only the texture/vertex
 *                    mix is reproduced.
 *
 * v04.66: Rv is the VERTEX colour, so the combine stages must name
 * GL_PRIMARY_COLOR. They used GL_PREVIOUS, which is the previous texture
 * unit's output - with a single texture unit that is the texture itself, so
 * FUNC_ADD came out as Rs + Rs (washed out) and FUNC_SUBTRACT as Rs - Rs
 * (black). Only the COMBINE modes were affected; MODULATE and REPLACE name a
 * single source and were already right, which is why the default-heavy scenes
 * looked plausible.
 *
 * Cached, but the cache key must be the TEXTURE UNIT, not the texture slot.
 *
 * v04.70: this used to keep one entry per texture slot (g_tex_env[slot] with
 * slot = g_tex_bound - 1) and that is wrong on GLES1: GL_TEXTURE_ENV is state
 * of the active texture unit, shared by every texture bound to it, not a
 * property of the texture object. Only unit 0 is ever used here, so there is
 * exactly ONE texenv mode in effect at any time.
 *
 * The failure it caused is exactly the reported symptom ("the top and the
 * bottom of the model use the same texture"). Sequence:
 *   bind A, env REPLACE  -> g_tex_env[A] = 1, GL = REPLACE
 *   bind B, env MODULATE -> g_tex_env[B] = 0, GL = MODULATE
 *   bind A, env REPLACE  -> g_tex_env[A] == 1 already -> early return,
 *                           but GL is still MODULATE from B's draw
 * so A is rendered with B's mode. Every later A draw keeps the wrong mode
 * because the stale per-slot entry never invalidates. That is a regression
 * against log196 (v04.60), which never called this function at all and let
 * everything run on GLES1's default GL_MODULATE.
 *
 * MODE_REPLACE also has to disable the colour array's influence, which GL
 * does for us: GL_REPLACE ignores the incoming vertex colour entirely. */
void vita_gl3d_texture_env(int mode) {
    if (!g_active || g_tex_bound <= 0 || g_tex_bound > GL3D_MAX_TEXTURES) {
        return;
    }
    /* single texture unit -> single cached mode */
    if (g_tex_env_unit0 == (signed char)mode) {
        return;
    }
    g_tex_env_unit0 = (signed char)mode;

    switch (mode) {
    case 1:                                     /* FUNC_REPLACE */
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        break;
    case 2:                                     /* FUNC_ADD: Rs + Rv */
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_PRIMARY_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_MODULATE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_ALPHA, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_ALPHA, GL_PRIMARY_COLOR);
        break;
    case 3:                                     /* FUNC_SUBTRACT: Rs - Rv */
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_SUBTRACT);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_PRIMARY_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_MODULATE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_ALPHA, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_ALPHA, GL_PRIMARY_COLOR);
        break;
    case 4:                                     /* FUNC_BLEND */
        /* (1-Rv)*Rs + Rv*blendColour, with Rv the shaded vertex colour.
         * GLES1's texenv cannot read blendColour (it is a per-material uniform,
         * not a texenv source) so the second term is out of reach. INTERPOLATE
         * still captures the shape of the formula - it mixes the texture with
         * the vertex colour by the texture's own alpha - which is much closer
         * than MODULATE: the fallback used to multiply the two, i.e. it always
         * darkened instead of interpolating. log197's CAPCOM title calls
         * setBlending(FUNC_BLEND) (see the note in Texture2D.java), so this
         * path is exercised, not theoretical. */
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
        glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_TEXTURE);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_PRIMARY_COLOR);
        glTexEnvi(GL_TEXTURE_ENV, GL_SRC2_RGB, GL_TEXTURE);
        break;
    case 0:                                     /* FUNC_MODULATE */
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        break;
    default:                                    /* unknown: GLES1's default */
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        break;
    }
}

/* v04.41: M3G Fog. GLES1 has real fog, so this is the accurate path; the
 * software rasteriser implements the same two curves (see vita_sw3d.c). */
void vita_gl3d_fog(int mode, int color, int near256, int far256,
                   int density1000) {
    float c[4];

    if (!g_active) {
        return;
    }
    if (g_fog_last[0] == mode && g_fog_last[1] == color
            && g_fog_last[2] == near256 && g_fog_last[3] == far256
            && g_fog_last[4] == density1000) {
        return;             /* unchanged since the last draw */
    }
    g_fog_last[0] = mode;
    g_fog_last[1] = color;
    g_fog_last[2] = near256;
    g_fog_last[3] = far256;
    g_fog_last[4] = density1000;

    if (mode == 0) {
        glDisable(GL_FOG);
        return;
    }
    c[0] = (float) ((color >> 16) & 0xFF) / 255.0f;
    c[1] = (float) ((color >> 8) & 0xFF) / 255.0f;
    c[2] = (float) (color & 0xFF) / 255.0f;
    c[3] = 1.0f;
    glEnable(GL_FOG);
    glFogfv(GL_FOG_COLOR, c);
    if (mode == 81) {           /* Fog.LINEAR */
        glFogi(GL_FOG_MODE, GL_LINEAR);
        glFogf(GL_FOG_START, (float) near256 / 256.0f);
        glFogf(GL_FOG_END, (float) far256 / 256.0f);
    } else {                    /* Fog.EXPONENTIAL */
        glFogi(GL_FOG_MODE, GL_EXP);
        glFogf(GL_FOG_DENSITY, (float) density1000 / 1000.0f);
    }
    /* No glHint(GL_FOG_HINT, ...): vitaGL's GLES headers do not define it. */
}

void vita_gl3d_texture_free(int handle) {
    if (handle <= 0 || handle > GL3D_MAX_TEXTURES || !g_tex_slot_used[handle - 1]) {
        return;
    }
    glDeleteTextures(1, &g_tex_slot[handle - 1]);
    g_tex_slot_used[handle - 1] = 0;
    /* v04.83: the slot is gone, so any UV multiplier loaded for it is stale.
     * Drop the cached identity claim; texture_bind() sets it up again. */
    g_tex_mat_slot = -1;
    /* v04.92: pair with the create line. A create that is never followed by a
     * free means the title keeps building new instances (churn), which is what
     * log209's two 120x90 walls with different distinct counts looked like. */
    if (g_tex_live > 0) {
        g_tex_live--;
    }
    gl3d_tex_probe(sceKernelGetProcessTimeWide(), "free", handle, 0, 0, 0);
    if (g_tex_bound == handle) {
        vita_gl3d_texture_bind(0);
    }
}

/* v04.02: the full M3G CompositingMode. `blend` is the raw JSR-184 value
 * (see vita_3d.h); `blend_color` is unused on this path because GLES has no
 * fragment shader here to mix it in, but the modes that do matter map
 * exactly:
 *
 *   REPLACE      no blend                       (was: no blend)
 *   ALPHA        SRC_ALPHA / 1-SRC_ALPHA        (was: same for ALL modes)
 *   ALPHA_ADD    SRC_ALPHA / ONE                (was: alpha over - wrong)
 *   MODULATE     DST_COLOR / ZERO               (was: alpha over - wrong)
 *   MODULATE_X2  DST_COLOR / SRC_COLOR          (was: alpha over - wrong)
 *
 * v04.42: alphaThreshold IS enforced here now. v04.02 claimed "GLES1 has no
 * alpha test" - that was WRONG: GLES1.0 has glAlphaFunc + GL_ALPHA_TEST, and
 * vitaGL implements both (GL_ALPHA_TEST, GL_GREATER and glAlphaFunc are in
 * vitaGL.h and libvitaGL.a). Without it, leaf/fence/foliage textures rendered
 * as solid quads on the hardware backend, which is the default one. */
void vita_gl3d_set_state(int cull, int blend, int depth_test, int depth_write,
                         int color_write, float alpha_threshold,
                         uint32_t blend_color) {
    (void)blend_color;
    if (!g_active) {
        return;
    }
    if (cull) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
    } else {
        glDisable(GL_CULL_FACE);
    }

    switch (blend) {
    case 64: /* ALPHA */
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        break;
    case 65: /* ALPHA_ADD */
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        break;
    case 66: /* MODULATE: dst = src*dst */
        glEnable(GL_BLEND);
        glBlendFunc(GL_DST_COLOR, GL_ZERO);
        break;
    case 67: /* MODULATE_X2: dst = 2*src*dst */
        glEnable(GL_BLEND);
        glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
        break;
    default: /* REPLACE and anything unknown */
        glDisable(GL_BLEND);
        break;
    }

    if (depth_test) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask(depth_write ? GL_TRUE : GL_FALSE);
    glColorMask(color_write ? GL_TRUE : GL_FALSE,
                color_write ? GL_TRUE : GL_FALSE,
                color_write ? GL_TRUE : GL_FALSE,
                color_write ? GL_TRUE : GL_FALSE);

    /* v04.42: real alpha test (see the note at the top of this function).
     * `alpha_threshold` is the M3G CompositingMode value, 0..1, where 0 means
     * "disabled". GL_GREATER matches the software rasteriser, which discards
     * when alpha < threshold (the specification's rule). */
    if (alpha_threshold > 0.0f) {
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, alpha_threshold);
    } else {
        glDisable(GL_ALPHA_TEST);
    }
}

/* v04.71: the rectangle M3G is actually drawing into, in top-left coordinates.
 *
 * vita_gl3d_present() used to copy the WHOLE GL surface (g_w x g_h) back to
 * the target at (0,0), ignoring this. A title whose viewport is a band
 * (log201: vp=0,105 240x140) therefore had its 3D scene stamped over the full
 * 240x320, overlapping the 2D UI above it - the reported "the top half and the
 * bottom half show the same thing". The GL surface is always the size of the M3G
 * target; only this rectangle is the part the title asked for.
 *
 * (the variables themselves are declared at the top of the file, because
 * vita_gl3d_begin() also uses them for glViewport - v04.74) */

void vita_gl3d_set_scissor(int x, int y, int w, int h) {
    if (!g_active) {
        return;
    }
    g_vp_seen = 1;
    /* remember it for present(); clamp to the surface so a bad rect from the
     * title cannot walk the copy loop off the end */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g_w) w = g_w - x;
    if (y + h > g_h) h = g_h - y;
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    g_vp_x = x; g_vp_y = y; g_vp_w = w; g_vp_h = h;

    if (x == 0 && y == 0 && w == g_w && h == g_h) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    if (w <= 0 || h <= 0) {
        /* nothing to draw (Graphics3D sends 0,0,0,0 for "outside the target").
         * Leaving SCISSOR_TEST enabled with an empty rect is correct: it makes
         * every draw a no-op. */
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 0, 0);
        return;
    }
    glEnable(GL_SCISSOR_TEST);
    /* GL's origin is bottom-left; the caller uses top-left. */
    glScissor(x, g_h - (y + h), w, h);
}

static void gl3d_diff_draw(int slot, int vertices) {
    if (g_diff_budget <= 0 || g_w != 240 || g_h != 320) return;
    unsigned index = g_diff_draws.count++;
    if (index < GL3D_DIFF_DRAW_SLOTS) {
        g_diff_draws.draw[index].slot = slot;
        g_diff_draws.draw[index].vertices = vertices;
    }
}

void vita_gl3d_draw_uv(const float *pos3, const float *uv2,
                       const uint8_t *rgba, int nverts) {
    int tex = g_tex_bound && uv2 != NULL;
    if (!g_active) {
        return;
    }
    /* v04.70: log201 showed the first-12-draws window is useless for a title
     * that runs several rounds: 极品飞车 was round 3, so g_dbg_draw was already
     * past 12 and NOTHING from the game being debugged was ever sampled. Switch
     * to "report each distinct texture binding once", which covers every round
     * and every texture no matter how many draws come before it.
     *
     * What each field decides:
     *   bound=0        -> no texture bound: vertex colour only. A flat fill is
     *                     then correct GL behaviour and the bug is upstream.
     *   tex=0          -> bound but uv2 == NULL, so we disable GL_TEXTURE_2D on
     *                     purpose (see the note below).
     *   bound>0 tex=1  -> the backend is told to texture; the loss is in the
     *                     sampler state (texenv / wrap / filter / sample UVs).
     * uv0/uv1 are the first two texcoords as IEEE bits: enough to see whether
     * they vary at all and whether they sit inside [0,1]. Never floats -
     * Float.toString throws on this VM. */
    {
        unsigned tid = (g_tex_bound > 0 && g_tex_bound <= GL3D_MAX_TEXTURES)
                           ? (unsigned)g_tex_slot[g_tex_bound - 1] : 0u;
        if (tid == 0 || !g_dbg_seen[tid & (GL3D_MAX_TEXTURES - 1)]) {
            if (tid != 0) {
                g_dbg_seen[tid & (GL3D_MAX_TEXTURES - 1)] = 1;
            }
            if (g_dbg_draw < 40) {
                g_dbg_draw++;
                crumb_printf("gl3d draw#%d bound=%d tex=%d nv=%d uv=%d texid=%u",
                             g_dbg_draw, g_tex_bound, tex, nverts,
                             (uv2 != NULL) ? 1 : 0, tid);
                if (uv2 != NULL && nverts >= 2) {
                    crumb_printf("gl3d draw#%d uv0=%08x,%08x uv1=%08x,%08x",
                                 g_dbg_draw, hxbits(uv2[0]), hxbits(uv2[1]),
                                 hxbits(uv2[2]), hxbits(uv2[3]));
                }
            }
        }
    }
    /* v04.10: a mesh can carry a texture WITHOUT texture coordinates.
     * Renderer.drawMesh() passes `(texHandle != 0) ? uv : null`, so the
     * combination "texture bound, uv2 == NULL" is reachable, and it used to
     * do glTexCoordPointer(2, GL_FLOAT, 0, NULL) - i.e. tell the GPU that
     * every texcoord lives at address 0. Whatever happens to be mapped there
     * is used as (s,t) for every vertex: the mesh comes out as one texel
     * blown up over the whole surface, or the fetch faults. M3G allows a
     * textured Appearance on a VertexBuffer with no TEXCOORD array, so this
     * must degrade instead of reading address 0.
     * Degrading means "draw it untextured": the vertex/material colour is
     * still meaningful, one stretched texel is not. */
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, pos3);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, rgba);
    if (g_tex_bound) {
        if (tex) {
            glEnable(GL_TEXTURE_2D);
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            glTexCoordPointer(2, GL_FLOAT, 0, uv2);
        } else {
            glDisable(GL_TEXTURE_2D);
        }
    }
    {
        /* v04.73: time the submit itself (see the note at g_t_draw). */
        gl3d_diff_draw(tex ? g_tex_bound : 0, nverts);
        unsigned long long td0 = gl3d_time_on() ? sceKernelGetProcessTimeWide() : 0;
        glDrawArrays(GL_TRIANGLES, 0, nverts);
        if (gl3d_time_on()) {
            g_t_draw += sceKernelGetProcessTimeWide() - td0;
            g_t_ndraw++;
        }
    }
    if (g_tex_bound) {
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glEnable(GL_TEXTURE_2D);
    }
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static uint32_t *g_diff_dst_prev;

static void gl3d_diff_flush(void) {
    if (g_diff_log_len == 0) return;
    crumb_write_raw(g_diff_log, g_diff_log_len);
    g_diff_log_len = 0;
}

static void gl3d_diff_release_samples(void) {
    free(g_diff_prev);
    g_diff_prev = NULL;
    g_diff_prev_ok = 0;
    free(g_diff_dst_prev);
    g_diff_dst_prev = NULL;
}

void vita_gl3d_diff_finish(void) {
    gl3d_diff_flush();
    gl3d_diff_release_samples();
    memset(&g_diff_draws, 0, sizeof(g_diff_draws));
    g_diff_previous_draws.timestamp = 0;
}

static void gl3d_diff_flush_timed(void) {
    if (g_diff_log_len == 0) return;
    unsigned long long start = g_diff_timed ? sceKernelGetProcessTimeWide() : 0;
    gl3d_diff_flush();
    if (g_diff_timed) g_t_present.diff_io += sceKernelGetProcessTimeWide() - start;
}

static void gl3d_diff_log(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

static void gl3d_diff_log(const char *fmt, ...) {
    unsigned long long start = g_diff_timed ? sceKernelGetProcessTimeWide() : 0;
    char *line = g_diff_log + g_diff_log_len;
    va_list args;
    va_start(args, fmt);
    int length = vsnprintf(line, GL3D_DIFF_LINE_SIZE, fmt, args);
    va_end(args);
    if (length >= 0) {
        if (length > GL3D_DIFF_LINE_SIZE - 3) length = GL3D_DIFF_LINE_SIZE - 3;
        line[length++] = '\r';
        line[length++] = '\n';
        g_diff_log_len += length;
    }
    if (g_diff_timed) g_t_present.diff_fmt += sceKernelGetProcessTimeWide() - start;
    if (!g_diff_batch) gl3d_diff_flush_timed();
}

static void gl3d_diff_draw_summary(const struct Gl3dDiffDraws *draws, const char *phase) {
    gl3d_diff_log("gl3d diff draws #%d %s us=%llu count=%u slot:nv="
                  "%d:%d,%d:%d,%d:%d,%d:%d,%d:%d,%d:%d",
                  g_diff_frames, phase, draws->timestamp, draws->count,
                  draws->draw[0].slot, draws->draw[0].vertices,
                  draws->draw[1].slot, draws->draw[1].vertices,
                  draws->draw[2].slot, draws->draw[2].vertices,
                  draws->draw[3].slot, draws->draw[3].vertices,
                  draws->draw[4].slot, draws->draw[4].vertices,
                  draws->draw[5].slot, draws->draw[5].vertices);
}

static unsigned gl3d_diff_rgba(const unsigned char *pixel) {
    return ((unsigned)pixel[0] << 24) | ((unsigned)pixel[1] << 16)
         | ((unsigned)pixel[2] << 8) | pixel[3];
}

static int gl3d_diff_sample(unsigned long long timestamp) {
    int left, top, right, bottom, changed = 0;
    int worst_delta = 0, worst_x = -1, worst_y = -1;
    unsigned before = 0, after = 0, sample = 0;
    size_t pixels;
    unsigned char *previous;
    /* v04.98: WHERE the changes are, not just how many.
     *
     * The narrow 1300-px box at [85,150)x[170,190) stayed perfectly still for
     * 296 samples in log213 while the user still saw the edge flicker. A fixed
     * box can only prove "this rectangle is stable" - it cannot find a moving
     * artefact somewhere else, and guessing new coordinates each round is the
     * loop this probe exists to break.
     *
     * So also record the extremes of the changed set: the topmost/bottommost
     * row and leftmost/rightmost column, plus how many changes fell on the
     * single worst row. A flickering horizontal edge shows up as one row with
     * a large count and tight min/max; a moving object spreads out. */
    int row_min = -1, row_max = -1, col_min = -1, col_max = -1;
    int hit_row = -1, hit_row_n = 0;
    int row_hist[320];
    int hh;

    if (g_diff_budget <= 0 || g_w != 240 || g_h != 320 || !g_vp_seen
        || g_vp_x != 0 || g_vp_y != 40 || g_vp_w != 240 || g_vp_h != 180) {
        g_diff_prev_ok = 0;
        return 0;
    }
    if (!g_diff_cfg_done) {
        gl3d_diff_read_cfg();
    }
    if (g_diff_budget <= 0) {
        return 0;
    }

    /* v04.98: the box defaults to the whole viewport, so the clamp is now
     * "intersect with the viewport" rather than "0 means unset". */
    left = g_diff_bx0;
    top = g_diff_by0;
    right = g_diff_bx1;
    bottom = g_diff_by1;
    if (left < 0) left = 0;
    if (right > g_w) right = g_w;
    if (top < g_vp_y) top = g_vp_y;
    if (bottom > g_vp_y + g_vp_h) bottom = g_vp_y + g_vp_h;
    if (left >= right || top >= bottom) {
        crumb_printf("gl3d diff: empty box in gameplay viewport");
        g_diff_budget = 0;
        return 0;
    }
    pixels = (size_t)(right - left) * (bottom - top);
    if (g_diff_prev == NULL) {
        g_diff_prev = malloc(pixels * 4);
        if (g_diff_prev == NULL) {
            crumb_printf("gl3d diff: shadow box malloc failed");
            g_diff_budget = 0;
            return 0;
        }
        crumb_printf("gl3d diff: vp=0,40 240x180 box=%d,%d..%d,%d budget=%d batch=%d",
                 left, top, right, bottom, g_diff_budget, g_diff_batch);
    }

    previous = g_diff_prev;
    for (hh = 0; hh < g_h; hh++) {
        row_hist[hh] = 0;
    }
    for (int row = top; row < bottom; row++) {
        const unsigned char *pixel = g_rb + ((size_t)(g_h - 1 - row) * g_w + left) * 4;
        for (int col = left; col < right; col++, pixel += 4, previous += 4) {
            if (g_diff_prev_ok && memcmp(pixel, previous, 4) != 0) {
                int delta = 0;
                changed++;
                for (int channel = 0; channel < 4; channel++) {
                    int component = abs((int)pixel[channel] - previous[channel]);
                    if (component > delta) delta = component;
                }
                /* v04.98: extent of the changed set. */
                if (row_min < 0 || row < row_min) row_min = row;
                if (row > row_max) row_max = row;
                if (col_min < 0 || col < col_min) col_min = col;
                if (col > col_max) col_max = col;
                if (row >= 0 && row < g_h) {
                    row_hist[row]++;
                }
                if (delta > worst_delta) {
                    worst_delta = delta;
                    worst_x = col;
                    worst_y = row;
                    before = gl3d_diff_rgba(previous);
                    after = gl3d_diff_rgba(pixel);
                }
            }
            memcpy(previous, pixel, 4);
        }
    }
    /* The row that carries the most changes: a horizontal edge flicker puts a
     * large count on one or two rows. */
    for (hh = 0; hh < g_h; hh++) {
        if (row_hist[hh] > hit_row_n) {
            hit_row_n = row_hist[hh];
            hit_row = hh;
        }
    }

    int sample_valid = g_diff_px >= 0 && g_diff_px < g_w
                    && g_diff_py >= g_vp_y && g_diff_py < g_vp_y + g_vp_h;
    if (sample_valid) {
        sample = gl3d_diff_rgba(g_rb + ((size_t)(g_h - 1 - g_diff_py) * g_w + g_diff_px) * 4);
    }
    gl3d_diff_log("gl3d diff#%d us=%llu prev=%d changed=%d/%u px=%d,%d valid=%d rgba=%08x "
                 "worst=%d,%d delta=%d %08x->%08x",
                 ++g_diff_frames, timestamp, g_diff_prev_ok, changed, (unsigned)pixels,
                 g_diff_px, g_diff_py, sample_valid, sample,
                 worst_x, worst_y, worst_delta, before, after);
    /* v04.98: second line, only when something moved - the geometry of the
     * change. `rows=`/`cols=` are inclusive extents, `hotrow=` is the row with
     * the most changes and how many it holds. One row holding most of them
     * means a horizontal edge; a rectangle covering the box means a repaint. */
    if (changed > 0) {
        gl3d_diff_log("gl3d diff#%d rows=%d..%d cols=%d..%d hotrow=%d n=%d",
                     g_diff_frames, row_min, row_max, col_min, col_max,
                     hit_row, hit_row_n);
    }
    g_diff_prev_ok = 1;
    --g_diff_budget;
    return changed;
}

/* v04.98: dst-side twin of gl3d_diff_sample().
 *
 * Same box, same clock, but reads what Java is about to receive instead of the
 * GL readback. Kept separate so the two can be compared line by line:
 *   readback changes, dst does not -> the copy is dropping it (impossible here,
 *                                     it is a plain memcpy, so this means the
 *                                     change was outside the copied surface)
 *   readback stable, dst changes   -> the copy itself is the culprit
 *   both stable                    -> the flicker is after present()
 */
static int gl3d_dst_sample(const uint32_t *dst, int dst_stride, int x, int y,
                            unsigned long long timestamp, int sampled) {
    static int prev_ok = 0;
    static int frames = 0;
    int left, top, right, bottom, changed = 0, row, col;
    int row_min = -1, row_max = -1, col_min = -1, col_max = -1, worst = 0;
    int wxp = -1, wyp = -1;
    unsigned bfore = 0, aftr = 0, pixels;

    if (!sampled) {
        prev_ok = 0;
        return 0;
    }
    left = g_diff_bx0;
    top = g_diff_by0;
    right = g_diff_bx1;
    bottom = g_diff_by1;
    if (left < 0) left = 0;
    if (right > g_w) right = g_w;
    if (top < g_vp_y) top = g_vp_y;
    if (bottom > g_vp_y + g_vp_h) bottom = g_vp_y + g_vp_h;
    if (left >= right || top >= bottom) {
        return 0;
    }
    pixels = (unsigned)(right - left) * (unsigned)(bottom - top);
    if (g_diff_dst_prev == NULL) {
        g_diff_dst_prev = malloc((size_t)pixels * sizeof(*g_diff_dst_prev));
        if (g_diff_dst_prev == NULL) {
            return 0;
        }
        prev_ok = 0;
    }
    for (row = top; row < bottom; row++) {
        const uint32_t *src = dst + (size_t)(y + row) * dst_stride + x + left;
        uint32_t *pv = g_diff_dst_prev + (size_t)(row - top) * (right - left);
        for (col = 0; col < right - left; col++) {
            uint32_t v = src[col];
            if (prev_ok && v != pv[col]) {
                int dr = abs((int)((v >> 16) & 0xFF) - (int)((pv[col] >> 16) & 0xFF));
                int dg = abs((int)((v >> 8) & 0xFF) - (int)((pv[col] >> 8) & 0xFF));
                int db = abs((int)(v & 0xFF) - (int)(pv[col] & 0xFF));
                int d = dr > dg ? dr : dg;
                if (db > d) d = db;
                if (d > 8) {
                    changed++;
                    if (row_min < 0 || row < row_min) row_min = row;
                    if (row > row_max) row_max = row;
                    if (left + col < col_min || col_min < 0) col_min = left + col;
                    if (left + col > col_max) col_max = left + col;
                    if (d > worst) {
                        worst = d; wxp = left + col; wyp = row;
                        bfore = pv[col]; aftr = v;
                    }
                }
            }
            pv[col] = v;
        }
    }
    frames++;
    if (changed > 0) {
        gl3d_diff_log("gl3d dst#%d us=%llu changed=%d/%u rows=%d..%d cols=%d..%d "
                     "worst=%d,%d d=%d %08x->%08x",
                     frames, timestamp, changed, pixels, row_min, row_max,
                     col_min, col_max, wxp, wyp, worst, bfore, aftr);
    } else if (frames <= 24 || frames % 20 == 0) {
        gl3d_diff_log("gl3d dst#%d us=%llu changed=0/%u", frames, timestamp, pixels);
    }
    prev_ok = 1;
    return changed;
}

unsigned vita_gl3d_present(uint32_t *dst, int dst_stride, int x, int y, int *timed) {
    unsigned long long t0, t1, copy_start = 0;
    *timed = 0;
    if (!g_active || !dst) {
        return 0;
    }
    *timed = gl3d_time_on();
    t0 = sceKernelGetProcessTimeWide();
    /* v03.42: REVERTED the v03.39 "read back only the scissor rectangle".
     *
     * It was measurably worthless. perf.log before and after:
     *     v03.38 (full readback)   flip=25.6  prepare=17.1
     *     v03.39 (viewport only)   flip=25.3  prepare=17.1
     * flip is dominated by sceDisplayWaitVblankStart (16.7 ms), and prepare did
     * not move at all, so nothing was won.
     *
     * What it DID cost is worse: the caller (m3g_native.c present()) then
     * converts all g_w*g_h pixels and hands the whole array to Java, so the
     * rows outside the scissor rectangle were never written by the readback
     * and stayed uninitialised malloc memory. log140's probe consequently
     * reported pure garbage:
     *     first=0x81504690   distinct=76780/76800   alpha!=0=56488
     * 56488 > the 33600-pixel viewport, i.e. impossible for real content, and
     * first looks like a heap pointer. I nearly read that as progress.
     * Reading the full surface again keeps the frame fully defined for the cost
     * of one extra glReadPixels, which the numbers say was free anyway. */
    glReadPixels(0, 0, g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, g_rb);
    /* v04.82: present() is the frame boundary, so the next frame's first
     * clear() may wipe the whole surface again (see vita_gl3d_clear). */
    g_frame_cleared = 0;
    t1 = sceKernelGetProcessTimeWide();
    int previous_diff_frames = g_diff_frames;
    g_diff_timed = *timed;
    unsigned long long previous_diff_io = g_t_present.diff_io;
    int readback_changed = gl3d_diff_sample(t1);
    int sampled = g_diff_frames != previous_diff_frames;
    if (*timed) {
        copy_start = sceKernelGetProcessTimeWide();
        g_t_present.readback += t1 - t0;
        g_t_present.diff += copy_start - t1;
    }
    /* GL rows are bottom-up; the 2D framebuffer is top-down.
     *
     * v04.77: back to copying the WHOLE surface, which is what log196 (v04.60)
     * did and what those screenshots were correct with.
     *
     * v04.71 restricted this to the M3G viewport rectangle and that was a
     * misdiagnosis. Renderer already squeezes clip space into the viewport
     * (sx = vpDrawW / vpW premultiplied into proj), so the 3D content sits
     * inside that band of the full 240x320 surface, and the band is also what
     * SCISSOR_TEST limits glClear to. Copying only the band therefore took the
     * right pixels - but it made present() depend on g_vp_*, and g_vp_* is
     * overwritten with the FULL surface every time bindTarget() calls
     * setScissor(0,0,vpW,vpH). Whenever a frame did not re-issue
     * setViewport() the copy fell back to the whole surface anyway, so the
     * restriction bought nothing and changed behaviour between frames.
     *
     * Copying everything is well defined: the rows outside the scissor keep
     * whatever was last drawn there, exactly as they did before v04.71, and the
     * 2D layer paints the surrounding UI over them. */
    {
        int row;
        for (row = 0; row < g_h; row++) {
            memcpy(dst + (size_t)(y + row) * dst_stride + x,
                   g_rb + (size_t)(g_h - 1 - row) * g_w * 4, (size_t)g_w * 4);
        }
    }
    /* v04.98: compare the FINAL dst pixels as well as the GL readback.
     *
     * The readback probe above proves what the GPU produced. It cannot see a
     * difference introduced by the row copy, and it says nothing about what
     * Java actually received. If the two disagree - readback stable, dst
     * changing, or vice versa - the loss is in this function; if both are
     * stable while the panel flickers, the loss is after present()
     * (drawRGB, the CDRAM double buffer, or the 2D layer). */
    unsigned long long dst_start = *timed ? sceKernelGetProcessTimeWide() : 0;
    int dst_changed = gl3d_dst_sample(dst, dst_stride, x, y, t1, sampled);
    if (sampled && (readback_changed || dst_changed) && g_diff_draw_events < 8
        && g_diff_previous_draws.timestamp != 0) {
        g_diff_draw_events++;
        g_diff_draws.timestamp = t1;
        gl3d_diff_draw_summary(&g_diff_previous_draws, "prev");
        gl3d_diff_draw_summary(&g_diff_draws, "curr");
    }
    g_diff_draws.timestamp = sampled ? t1 : 0;
    g_diff_previous_draws = g_diff_draws;
    memset(&g_diff_draws, 0, sizeof(g_diff_draws));
    if (sampled && (g_diff_frames % GL3D_DIFF_BATCH_FRAMES == 0 || g_diff_budget == 0)) {
        gl3d_diff_flush_timed();
        if (g_diff_budget == 0) {
            gl3d_diff_release_samples();
            crumb_printf("gl3d diff: sampling complete");
        }
    }
    /* v04.73: one report per present() is a natural window boundary - a title
     * calls present once per frame, and the Java side's "ptime" uses the same
     * frame count, so the two lines can be read side by side.
     *
     * The numbers that matter: us/draw is how long ONE glDrawArrays takes. If
     * that is hundreds of microseconds while nv is a few hundred vertices, the
     * GPU is being stalled by something else (a readback, a texture upload, a
     * state change); if it scales with nv, the frame is geometry-bound and the
     * fix is fewer vertices, not fewer calls.
     *
     * Budget: GL3D_TBUDGET_WINDOWS windows, then this goes quiet for the rest
     * of the session. */
    if (*timed) {
        unsigned long long report_start = sceKernelGetProcessTimeWide();
        g_t_present.copy += dst_start - copy_start;
        g_t_present.diff += report_start - dst_start;
        unsigned long long diff_io = g_t_present.diff_io - previous_diff_io;
        if (diff_io > g_t_present.diff_io_max) g_t_present.diff_io_max = diff_io;
        g_t_frames++;
        if (g_t_frames % 20 == 0) {
            unsigned long long ud = (g_t_ndraw > 0) ? (g_t_draw / (unsigned)g_t_ndraw) : 0;
            /* v04.81 DIAGNOSTIC: classify what the GPU actually produced.
             * log205 shows solid white silhouettes over black with no texture
             * detail, while crumb.log proves a distinct texture is bound for
             * every draw. Guessing at texenv/wrap/filter keeps failing, so
             * measure the framebuffer:
             *   all black          -> nothing drawn
             *   only black/white   -> sampler returns a constant, texture never
             *                         sampled (TEXTURE_2D off / unit / texcoords)
             *   many other colours -> 3D fine, loss is later (blit/2D overpaint)
             */
            int y0 = (g_vp_seen && g_vp_h > 0) ? g_vp_y : 0;
            int y1 = (g_vp_seen && g_vp_h > 0) ? (g_vp_y + g_vp_h) : g_h;
            int nblack = 0, nwhite = 0, nother = 0, firstOther = 0, k;
            if (y0 < 0) y0 = 0;
            if (y1 > g_h) y1 = g_h;
            for (k = y0; k < y1; k++) {
                const unsigned char *p = g_rb + (size_t)k * g_w * 4;
                int j;
                for (j = 0; j < g_w; j++) {
                    unsigned r = p[j*4], gq = p[j*4+1], b = p[j*4+2];
                    if (r == 0 && gq == 0 && b == 0) nblack++;
                    else if (r > 0xE0 && gq > 0xE0 && b > 0xE0) nwhite++;
                    else { nother++; if (firstOther == 0) firstOther = (int)((r<<16)|(gq<<8)|b); }
                }
            }
            crumb_printf("gl3d t window_frames=20: draws=%d draw_us_sum=%llu (%llu us/draw) "
                         "present_last_us=%u n=%dx%d fb y=%d..%d black=%d white=%d other=%d first=%06x",
                         g_t_ndraw, g_t_draw, ud, (unsigned)(t1 - t0), g_w, g_h,
                         y0, y1, nblack, nwhite, nother, firstOther);
            g_t_draw = 0;
            g_t_ndraw = 0;
            g_t_budget--;
            if (g_t_budget == 0) {
                crumb_printf("gl3d t: budget spent, backend timing OFF");
            }
            g_t_present.report += sceKernelGetProcessTimeWide() - report_start;
        }
    }
    return (unsigned)(t1 - t0);
}

void vita_gl3d_present_finish(unsigned long long frame_stats_us) {
    g_t_present.frame_stats += frame_stats_us;
    if (g_t_frames % 20 != 0) return;

    crumb_printf("gl3d present split frames=%d samples=20 us_sum: "
                 "readback=%llu diff=%llu copy=%llu gl_report=%llu frame_stats=%llu",
                 g_t_frames, g_t_present.readback, g_t_present.diff,
                 g_t_present.copy, g_t_present.report, g_t_present.frame_stats);
    crumb_printf("gl3d diff split frames=%d samples=20 mode=%s us_sum: scan=%llu fmt=%llu io=%llu io_max_us=%llu",
                 g_t_frames, g_diff_batch ? "batch" : "sync",
                 g_t_present.diff - g_t_present.diff_fmt - g_t_present.diff_io,
                 g_t_present.diff_fmt, g_t_present.diff_io, g_t_present.diff_io_max);
    memset(&g_t_present, 0, sizeof(g_t_present));
}

void vita_gl3d_clear(uint32_t rgba, int clear_depth, int clear_color) {
    GLbitfield bits = 0;
    if (!g_active) {
        return;
    }
    vita_gl3d_begin();
    if (clear_color) {
        glClearColor((float)(rgba & 0xFF) / 255.0f,
                     (float)((rgba >> 8) & 0xFF) / 255.0f,
                     (float)((rgba >> 16) & 0xFF) / 255.0f,
                     (float)((rgba >> 24) & 0xFF) / 255.0f);
        bits |= GL_COLOR_BUFFER_BIT;
    }
    if (clear_depth) {
        bits |= GL_DEPTH_BUFFER_BIT;
    }
    /* v04.82: glClear is affected by GL_SCISSOR_TEST, and that is what broke
     * the two-viewport layout.
     *
     * 生化危机 paints two viewports per frame: 0,40 240x180 for the main view
     * and 0,105 240x140 for the floor map below it. setViewport() -> scissor,
     * so each clear() only erased its own band while the other band kept the
     * PREVIOUS viewport's pixels. Measured from the screenshots: in log196 (the
     * build that looked right) the two halves are 41% similar, i.e. they really
     * show different things, while log205 is 93% similar - the lower band came
     * out as a copy of the upper one.
     *
     * Only the FIRST clear of a frame may clear the whole surface, though:
     * later viewports in the same frame must not erase what was already drawn
     * (that would leave only the last viewport visible). g_frame_cleared is
     * reset in present(), which is the frame boundary.
     *
     * Clearing everything on the first call is safe because Renderer maps clip
     * space into the viewport rectangle before handing over the MVP, so nothing
     * is ever drawn outside the bands; the untouched rows hold the clear colour
     * until the 2D layer paints the surrounding UI over them. */
    if (bits != 0) {
        if (!g_frame_cleared) {
            g_frame_cleared = 1;
            glDisable(GL_SCISSOR_TEST);
            glClear(bits);
            /* leave SCISSOR_TEST disabled: present() copies the full surface,
             * and the draws that follow are already limited by the viewport
             * mapping in the MVP. */
        } else {
            glClear(bits);
        }
    }
}

/* The whole MVP goes into MODELVIEW with an identity PROJECTION, so clip
 * space is exactly MVP * v, matching the software backend. */
void vita_gl3d_set_mvp(const float m[16]) {
    if (!g_active) {
        return;
    }
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(m);
}

void vita_gl3d_draw(const float *pos3, const uint8_t *rgba, int nverts) {
    if (!g_active) {
        return;
    }
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, pos3);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, rgba);
    gl3d_diff_draw(0, nverts);
    glDrawArrays(GL_TRIANGLES, 0, nverts);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}
