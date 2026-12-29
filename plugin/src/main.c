/* SPDX-License-Identifier: MIT */
/* VitaLens Universal GXM TBDR & Split-Pool Memory Inspector (.suprx)
 * Drop-in TaiHEN user plugin for ANY retail game, Unity port, vitaGL port,
 * or static recompilation without recompiling the target binary.
 *
 * Config: ux0:data/VitaLens/<TITLEID>.ini (falls back to default.ini)
 * Output: ux0:data/VitaLens/<TITLEID>_gxm.log
 */

#include <psp2/appmgr.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/threadmgr/lw_mutex.h>
#include <psp2/kernel/threadmgr/thread.h>
#include <taihen.h>
#include <stdint.h>

#define VLENS_MAX_HOOKS 16
#define VLENS_MAX_RTS   64
#define VLENS_MAX_PASS  48

enum {
    HK_RT_MEMSIZE = 0,
    HK_CREATE_RT,
    HK_DESTROY_RT,
    HK_COLOR_SURF,
    HK_CREATE_FP,
    HK_BEGIN_SCENE,
    HK_END_SCENE,
    HK_DRAW,
    HK_DRAW_INST,
    HK_FINISH,
    HK_DISP_Q,
    HK_WAIT_SETFB
};

typedef struct {
    int enable_log;
    int report_frames;
    int disable_msaa;
    int kill_force_load;
    int fps_cap;
} PluginCfg;

typedef struct {
    const SceGxmRenderTarget *rt;
    uint16_t w, h, scenes, orig_msaa, eff_msaa;
} RtRec;

typedef struct {
    uint16_t rt_w, rt_h, rt_msaa;
    uint16_t col_w, col_h;
    uint32_t col_fmt, dep_fmt;
    uint8_t  has_col, has_dep, dep_load, dep_store;
    uint32_t draws, indices, cpu_us;
} PassRec;

static PluginCfg            g_cfg;
static char                 g_titleid[16];
static char                 g_log_path[128];
static SceUID               g_hk_uid[VLENS_MAX_HOOKS];
static tai_hook_ref_t       g_hk_ref[VLENS_MAX_HOOKS];
static SceKernelLwMutexWork g_mtx;
static int                  g_mtx_ready = 0;

static RtRec    g_rts[VLENS_MAX_RTS];
static int      g_rt_count = 0;

static PassRec  g_passes[VLENS_MAX_PASS];
static int      g_pass_count = 0;
static int      g_active_pass = -1;
/* SceGxm contexts are single-threaded: unlocked pointer lets hk_draw/hk_draw_inst run with 0 locks! */
static PassRec *g_cur_pass = NULL;
static uint64_t g_pass_t0 = 0;

static uint64_t g_win_t0 = 0;
static uint64_t g_last_present = 0;
static uint64_t g_last_vblank_us = 0;
static uint32_t g_total_frames = 0;
static uint32_t g_win_frames = 0;
static uint64_t g_ft_sum = 0;
static uint32_t g_ft_min = 0xFFFFFFFFu;
static uint32_t g_ft_max = 0;
static uint64_t g_scene_cpu_sum = 0;
static uint64_t g_finish_sum = 0;
static uint64_t g_vblank_sum = 0;
static uint32_t g_fload_killed = 0;
static uint32_t g_msaa_stripped = 0;

/* Double-buffered async snapshot queue + persistent SceUID fd on low-priority Core 2 thread */
static char              g_log_bufs[2][8192];
static int               g_log_lens[2];
static volatile uint32_t g_log_write = 0;
static volatile uint32_t g_log_read  = 0;
static SceUID            g_log_fd    = -1;
static SceUID            g_log_sema  = -1;
static SceUID            g_log_tid   = -1;
static volatile int      g_log_stop  = 0;

static inline void lock_state(void) {
    if (g_mtx_ready) sceKernelLockLwMutex(&g_mtx, 1, NULL);
}

static inline void unlock_state(void) {
    if (g_mtx_ready) sceKernelUnlockLwMutex(&g_mtx, 1);
}

static int clamp_append(int pos, int cap, int n) {
    if (cap <= 0) return 0;
    if (pos >= cap - 1) return cap - 1;
    if (n <= 0) return pos;
    int rem = (cap - 1) - pos;
    return pos + ((n < rem) ? n : rem);
}

#define APPEND_FMT(buf, pos, ...) \
    ((pos) = clamp_append((pos), (int)sizeof(buf), \
        ((pos) < (int)sizeof(buf) - 1) \
            ? sceClibSnprintf((buf) + (pos), (size_t)((int)sizeof(buf) - (pos)), __VA_ARGS__) \
            : 0))

static void log_write_persistent(const char *s, int len) {
    if (!g_cfg.enable_log || len <= 0) return;
    if (g_log_fd < 0) {
        g_log_fd = sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    }
    if (g_log_fd >= 0) {
        if (sceIoWrite(g_log_fd, s, (SceSize)len) < 0) {
            sceIoClose(g_log_fd);
            g_log_fd = -1;
        }
    }
}

static int logger_thread_entry(SceSize args, void *argp) {
    (void)args; (void)argp;
    for (;;) {
        uint32_t r = __atomic_load_n(&g_log_read, __ATOMIC_RELAXED);
        uint32_t w = __atomic_load_n(&g_log_write, __ATOMIC_ACQUIRE);
        while (r != w) {
            uint32_t slot = r & 1u;
            log_write_persistent(g_log_bufs[slot], g_log_lens[slot]);
            r++;
            __atomic_store_n(&g_log_read, r, __ATOMIC_RELEASE);
            w = __atomic_load_n(&g_log_write, __ATOMIC_ACQUIRE);
        }
        if (__atomic_load_n(&g_log_stop, __ATOMIC_ACQUIRE)) break;
        sceKernelWaitSema(g_log_sema, 1, NULL);
    }
    return 0;
}

static int parse_int_val(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '=') p++;
    int v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        p++;
    }
    return v;
}

static int starts_with(const char *s, const char *pre) {
    while (*pre) {
        if (*s++ != *pre++) return 0;
    }
    return 1;
}

static void load_ini_file(const char *path) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return;
    char tmp[1024];
    int rd = sceIoRead(fd, tmp, sizeof(tmp) - 1);
    sceIoClose(fd);
    if (rd <= 0) return;
    tmp[rd] = '\0';

    char *p = tmp;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        if (*p) *p++ = '\0';
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '\0' || *line == '#' || *line == ';') continue;
        if (starts_with(line, "enable_log"))           g_cfg.enable_log      = parse_int_val(line + 10);
        else if (starts_with(line, "report_frames"))   g_cfg.report_frames   = parse_int_val(line + 13);
        else if (starts_with(line, "disable_msaa"))    g_cfg.disable_msaa    = parse_int_val(line + 12);
        else if (starts_with(line, "kill_force_load")) g_cfg.kill_force_load = parse_int_val(line + 15);
        else if (starts_with(line, "fps_cap"))         g_cfg.fps_cap         = parse_int_val(line + 7);
    }
}

static RtRec *find_rt_locked(const SceGxmRenderTarget *rt) {
    for (int i = 0; i < g_rt_count; ++i) {
        if (g_rts[i].rt == rt) return &g_rts[i];
    }
    return NULL;
}

static int flush_window_locked(uint64_t now) {
    uint64_t el = (g_win_t0 > 0 && now > g_win_t0) ? (now - g_win_t0) : 1;
    uint32_t wf = g_win_frames ? g_win_frames : 1;
    uint32_t fps_x10 = (uint32_t)(((uint64_t)g_win_frames * 10000000ULL) / el);

    int signaled = 0;
    if (g_cfg.enable_log) {
        uint32_t w = __atomic_load_n(&g_log_write, __ATOMIC_RELAXED);
        uint32_t r = __atomic_load_n(&g_log_read, __ATOMIC_ACQUIRE);
        if ((w - r) < 2u) {
            uint32_t slot = w & 1u;
            char *dst = g_log_bufs[slot];
            int cap = (int)sizeof(g_log_bufs[slot]);

            SceKernelFreeMemorySizeInfo mi;
            sceClibMemset(&mi, 0, sizeof(mi));
            mi.size = sizeof(mi);
            sceKernelGetFreeMemorySize(&mi);

            int pos = 0;
            pos = clamp_append(pos, cap, sceClibSnprintf(dst + pos, (size_t)(cap - pos),
                "VLENS_SUPRX_WIN title=%s frame=%u win=%u fps=%u.%u avg_us=%u min_us=%u max_us=%u "
                "scene_cpu_us=%u gxm_finish_us=%u vblank_us=%u passes=%d "
                "user_free_kib=%u cdram_free_kib=%u phy_free_kib=%u "
                "opt_msaa_stripped=%u opt_fload_killed=%u\n",
                g_titleid, g_total_frames, g_win_frames, fps_x10 / 10, fps_x10 % 10,
                (uint32_t)(g_ft_sum / wf), (g_ft_min == 0xFFFFFFFFu) ? 0u : g_ft_min, g_ft_max,
                (uint32_t)(g_scene_cpu_sum / wf), (uint32_t)(g_finish_sum / wf), (uint32_t)(g_vblank_sum / wf),
                g_pass_count,
                (uint32_t)(mi.size_user / 1024), (uint32_t)(mi.size_cdram / 1024), (uint32_t)(mi.size_phycont / 1024),
                g_msaa_stripped, g_fload_killed));

            for (int i = 0; i < g_pass_count && pos < cap - 220; ++i) {
                const PassRec *pr = &g_passes[i];
                pos = clamp_append(pos, cap, sceClibSnprintf(dst + pos, (size_t)(cap - pos),
                    "VLENS_SUPRX_PASS idx=%d rt=%ux%u msaa=%u col=%u(%ux%u,0x%x) dep=%u(0x%x,ld=%u,st=%u) draws=%u indices=%u cpu_us=%u\n",
                    i, pr->rt_w, pr->rt_h, pr->rt_msaa,
                    pr->has_col, pr->col_w, pr->col_h, pr->col_fmt,
                    pr->has_dep, pr->dep_fmt, pr->dep_load, pr->dep_store,
                    pr->draws, pr->indices, pr->cpu_us));
            }
            g_log_lens[slot] = pos;
            __atomic_store_n(&g_log_write, w + 1u, __ATOMIC_RELEASE);
            signaled = 1;
        }
    }

    g_win_t0        = now;
    g_win_frames    = 0;
    g_ft_sum        = 0;
    g_ft_min        = 0xFFFFFFFFu;
    g_ft_max        = 0;
    g_scene_cpu_sum = 0;
    g_finish_sum    = 0;
    g_vblank_sum    = 0;
    return signaled;
}

/* =========================================================================
 * SceGxm & SceDisplay Hooks
 * ========================================================================= */

/* Real SceGxm ABI: 2 arguments (params, driverMemSize) */
static int hk_rt_memsize(const SceGxmRenderTargetParams *params, unsigned int *driverMemSize) {
    if (g_cfg.disable_msaa && params && params->multisampleMode != SCE_GXM_MULTISAMPLE_NONE) {
        SceGxmRenderTargetParams mod = *params;
        mod.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        return TAI_CONTINUE(int, g_hk_ref[HK_RT_MEMSIZE], &mod, driverMemSize);
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_RT_MEMSIZE], params, driverMemSize);
}

static int hk_create_rt(const SceGxmRenderTargetParams *params, SceGxmRenderTarget **rt) {
    SceGxmRenderTargetParams mod;
    const SceGxmRenderTargetParams *use = params;
    uint16_t orig_msaa = params ? (uint16_t)params->multisampleMode : 0;
    int stripped = 0;
    if (g_cfg.disable_msaa && params && params->multisampleMode != SCE_GXM_MULTISAMPLE_NONE) {
        mod = *params;
        mod.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        use = &mod;
        stripped = 1;
    }
    int r = TAI_CONTINUE(int, g_hk_ref[HK_CREATE_RT], use, rt);
    if (r >= 0 && rt && *rt && use) {
        lock_state();
        if (stripped) g_msaa_stripped++;
        RtRec *e = find_rt_locked(*rt);
        if (!e && g_rt_count < VLENS_MAX_RTS) {
            e = &g_rts[g_rt_count++];
        }
        if (e) {
            e->rt        = *rt;
            e->w         = use->width;
            e->h         = use->height;
            e->scenes    = use->scenesPerFrame;
            e->orig_msaa = orig_msaa;
            e->eff_msaa  = (uint16_t)use->multisampleMode;
        }
        unlock_state();
    }
    return r;
}

static int hk_destroy_rt(SceGxmRenderTarget *rt) {
    if (rt) {
        lock_state();
        for (int i = 0; i < g_rt_count; ++i) {
            if (g_rts[i].rt == rt) {
                g_rts[i] = g_rts[--g_rt_count];
                break;
            }
        }
        unlock_state();
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_DESTROY_RT], rt);
}

static int hk_color_surf(SceGxmColorSurface *surf, SceGxmColorFormat fmt, SceGxmColorSurfaceType type,
                         SceGxmColorSurfaceScaleMode scale, SceGxmOutputRegisterSize out_sz,
                         uint32_t w, uint32_t h, uint32_t stride, void *data) {
    if (g_cfg.disable_msaa && scale != SCE_GXM_COLOR_SURFACE_SCALE_NONE) {
        scale = SCE_GXM_COLOR_SURFACE_SCALE_NONE;
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_COLOR_SURF], surf, fmt, type, scale, out_sz, w, h, stride, data);
}

static int hk_create_fp(SceGxmShaderPatcher *patcher, SceGxmShaderPatcherId id,
                        SceGxmOutputRegisterFormat out_fmt, SceGxmMultisampleMode msaa,
                        const SceGxmBlendInfo *blend, const SceGxmProgram *vp,
                        SceGxmFragmentProgram **out_fp) {
    if (g_cfg.disable_msaa && msaa != SCE_GXM_MULTISAMPLE_NONE) {
        msaa = SCE_GXM_MULTISAMPLE_NONE;
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_CREATE_FP], patcher, id, out_fmt, msaa, blend, vp, out_fp);
}

static int hk_begin_scene_fload_only(SceGxmContext *ctx, uint32_t flags, const SceGxmRenderTarget *rt,
                                     const SceGxmValidRegion *vr, SceGxmSyncObject *vsync, SceGxmSyncObject *fsync,
                                     const SceGxmColorSurface *col, const SceGxmDepthStencilSurface *dep) {
    SceGxmDepthStencilSurface dep_mod;
    const SceGxmDepthStencilSurface *use_dep = dep;
    if (dep && sceGxmDepthStencilSurfaceGetForceLoadMode(dep) == SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED) {
        dep_mod = *dep;
        sceGxmDepthStencilSurfaceSetForceLoadMode(&dep_mod, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        use_dep = &dep_mod;
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_BEGIN_SCENE], ctx, flags, rt, vr, vsync, fsync, col, use_dep);
}

static int hk_begin_scene(SceGxmContext *ctx, uint32_t flags, const SceGxmRenderTarget *rt,
                          const SceGxmValidRegion *vr, SceGxmSyncObject *vsync, SceGxmSyncObject *fsync,
                          const SceGxmColorSurface *col, const SceGxmDepthStencilSurface *dep) {
    SceGxmDepthStencilSurface dep_mod;
    const SceGxmDepthStencilSurface *use_dep = dep;
    uint8_t dload = 0, dstore = 0;
    int killed = 0;

    if (dep) {
        dload  = (uint8_t)(sceGxmDepthStencilSurfaceGetForceLoadMode(dep) ==
                           SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
        dstore = (uint8_t)(sceGxmDepthStencilSurfaceGetForceStoreMode(dep) ==
                           SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        if (g_cfg.kill_force_load && dload) {
            dep_mod = *dep;
            sceGxmDepthStencilSurfaceSetForceLoadMode(&dep_mod, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            use_dep = &dep_mod;
            dload   = 0;
            killed  = 1;
        }
    }

    lock_state();
    if (killed) g_fload_killed++;
    if (g_pass_count < VLENS_MAX_PASS) {
        g_active_pass = g_pass_count++;
        PassRec *pr = &g_passes[g_active_pass];
        sceClibMemset(pr, 0, sizeof(*pr));
        const RtRec *rr = find_rt_locked(rt);
        if (rr) { pr->rt_w = rr->w; pr->rt_h = rr->h; pr->rt_msaa = rr->eff_msaa; }
        if (col && sceGxmColorSurfaceGetData(col) != NULL) {
            unsigned int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            sceGxmColorSurfaceGetClip(col, &x0, &y0, &x1, &y1);
            pr->has_col = 1;
            pr->col_w   = (uint16_t)(x1 - x0 + 1u);
            pr->col_h   = (uint16_t)(y1 - y0 + 1u);
            pr->col_fmt = (uint32_t)sceGxmColorSurfaceGetFormat(col);
        }
        if (use_dep) {
            pr->has_dep   = 1;
            pr->dep_fmt   = (uint32_t)sceGxmDepthStencilSurfaceGetFormat(use_dep);
            pr->dep_load  = dload;
            pr->dep_store = dstore;
        }
        g_cur_pass = pr;
    } else {
        g_active_pass = -1;
        g_cur_pass    = NULL;
    }
    g_pass_t0 = sceKernelGetProcessTimeWide();
    unlock_state();

    return TAI_CONTINUE(int, g_hk_ref[HK_BEGIN_SCENE], ctx, flags, rt, vr, vsync, fsync, col, use_dep);
}

static int hk_end_scene(SceGxmContext *ctx, const SceGxmNotification *vn, const SceGxmNotification *fn) {
    int r = TAI_CONTINUE(int, g_hk_ref[HK_END_SCENE], ctx, vn, fn);
    uint64_t now = sceKernelGetProcessTimeWide();
    g_cur_pass = NULL;
    lock_state();
    uint64_t dt = (now >= g_pass_t0) ? (now - g_pass_t0) : 0;
    g_scene_cpu_sum += dt;
    if (g_active_pass >= 0) {
        g_passes[g_active_pass].cpu_us = (uint32_t)dt;
        g_active_pass = -1;
    }
    unlock_state();
    return r;
}

/* Lock-free draw hooks (~3 instructions): SceGxm contexts are strictly single-threaded */
static int hk_draw(SceGxmContext *ctx, SceGxmPrimitiveType prim, SceGxmIndexFormat fmt,
                   const void *idx, uint32_t count) {
    PassRec *pr = g_cur_pass;
    if (pr) {
        pr->draws++;
        pr->indices += count;
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_DRAW], ctx, prim, fmt, idx, count);
}

/* In SceGxmDrawInstanced, indexCount is ALREADY total indices across instances (indexWrap is modulo) */
static int hk_draw_inst(SceGxmContext *ctx, SceGxmPrimitiveType prim, SceGxmIndexFormat fmt,
                        const void *idx, uint32_t indexCount, uint32_t indexWrap) {
    PassRec *pr = g_cur_pass;
    if (pr) {
        pr->draws++;
        pr->indices += indexCount;
    }
    return TAI_CONTINUE(int, g_hk_ref[HK_DRAW_INST], ctx, prim, fmt, idx, indexCount, indexWrap);
}

static int hk_finish(SceGxmContext *ctx) {
    uint64_t t0 = sceKernelGetProcessTimeWide();
    int r = TAI_CONTINUE(int, g_hk_ref[HK_FINISH], ctx);
    uint64_t dt = sceKernelGetProcessTimeWide() - t0;
    lock_state();
    g_finish_sum += dt;
    unlock_state();
    return r;
}

static int hk_disp_q(SceGxmSyncObject *old_s, SceGxmSyncObject *new_s, const void *cb_data) {
    int r = TAI_CONTINUE(int, g_hk_ref[HK_DISP_Q], old_s, new_s, cb_data);
    uint64_t now = sceKernelGetProcessTimeWide();
    int wake_logger = 0;

    lock_state();
    g_cur_pass = NULL;
    g_total_frames++;
    if (g_last_present == 0) {
        /* Anchor window start at first present so window-1 avg_us and fps have exact N intervals */
        g_last_present = now;
        g_win_t0       = now;
    } else {
        uint32_t ft = (now >= g_last_present) ? (uint32_t)(now - g_last_present) : 0u;
        g_ft_sum += ft;
        if (ft < g_ft_min) g_ft_min = ft;
        if (ft > g_ft_max) g_ft_max = ft;
        g_last_present = now;
        g_win_frames++;

        int interval = g_cfg.report_frames > 0 ? g_cfg.report_frames : 120;
        if ((int)g_win_frames >= interval) {
            wake_logger = flush_window_locked(now);
        }
    }
    g_pass_count = 0;
    unlock_state();

    if (wake_logger && g_log_sema >= 0) {
        sceKernelSignalSema(g_log_sema, 1);
    }
    return r;
}

static int hk_wait_setfb(void) {
    uint64_t t0 = sceKernelGetProcessTimeWide();
    int r = TAI_CONTINUE(int, g_hk_ref[HK_WAIT_SETFB]);
    uint64_t now = sceKernelGetProcessTimeWide();

    if (g_cfg.fps_cap > 0 && g_cfg.fps_cap < 60 && g_last_vblank_us > 0 && now >= g_last_vblank_us) {
        uint64_t target_us = 1000000ULL / (uint64_t)g_cfg.fps_cap;
        uint64_t elapsed   = now - g_last_vblank_us;
        if (elapsed + 4000ULL < target_us) {
            if (g_cfg.fps_cap == 30) {
                /* Wait one extra VBlank ONLY if frame finished ahead of 30fps budget */
                r = TAI_CONTINUE(int, g_hk_ref[HK_WAIT_SETFB]);
            } else {
                sceKernelDelayThread((SceUInt)(target_us - elapsed));
            }
            now = sceKernelGetProcessTimeWide();
        }
    }
    g_last_vblank_us = now;

    lock_state();
    g_vblank_sum += (now >= t0) ? (now - t0) : 0;
    unlock_state();
    return r;
}

static void add_hk(int slot, uint32_t nid, const void *fn) {
    g_hk_uid[slot] = taiHookFunctionImport(&g_hk_ref[slot], TAI_MAIN_MODULE, TAI_ANY_LIBRARY, nid, fn);
}

void _start() __attribute__((weak, alias("module_start")));

int module_start(SceSize argc, const void *args) {
    (void)argc; (void)args;
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/VitaLens", 0777);

    if (sceKernelCreateLwMutex(&g_mtx, "vlens_suprx", 0, 0, NULL) >= 0) {
        g_mtx_ready = 1;
    }

    sceClibMemset(g_titleid, 0, sizeof(g_titleid));
    if (sceAppMgrAppParamGetString(0, 12, g_titleid, sizeof(g_titleid)) < 0 || !g_titleid[0]) {
        sceClibSnprintf(g_titleid, sizeof(g_titleid), "DEFAULT");
    }

    g_cfg.enable_log      = 1;
    g_cfg.report_frames   = 120;
    g_cfg.disable_msaa    = 0;
    g_cfg.kill_force_load = 0;
    g_cfg.fps_cap         = 0;

    load_ini_file("ux0:data/VitaLens/default.ini");
    char ini_path[128];
    sceClibSnprintf(ini_path, sizeof(ini_path), "ux0:data/VitaLens/%s.ini", g_titleid);
    load_ini_file(ini_path);
    sceClibSnprintf(g_log_path, sizeof(g_log_path), "ux0:data/VitaLens/%s_gxm.log", g_titleid);

    if (g_cfg.enable_log) {
        g_log_fd = sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        int pos = 0;
        APPEND_FMT(g_log_bufs[0], pos,
            "VLENS_SUPRX_INIT version=1.0.0 title=%s report_frames=%d disable_msaa=%d kill_force_load=%d fps_cap=%d\n",
            g_titleid, g_cfg.report_frames, g_cfg.disable_msaa, g_cfg.kill_force_load, g_cfg.fps_cap);
        log_write_persistent(g_log_bufs[0], pos);

        __atomic_store_n(&g_log_stop, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_log_write, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_log_read, 0u, __ATOMIC_RELEASE);
        g_log_sema = sceKernelCreateSema("vlens_log_sem", 0, 0, 4, NULL);
        if (g_log_sema >= 0) {
            /* Low-priority Core 2 logger thread: eliminates 5-30 ms present hitches on Core 0 */
            g_log_tid = sceKernelCreateThread("vlens_log_w2", logger_thread_entry,
                                              0x10000100, 0x4000, 0,
                                              SCE_KERNEL_CPU_MASK_USER_2, NULL);
            if (g_log_tid >= 0) {
                if (sceKernelStartThread(g_log_tid, 0, NULL) < 0) {
                    sceKernelDeleteThread(g_log_tid);
                    g_log_tid = -1;
                }
            }
        }
    }

    for (int i = 0; i < VLENS_MAX_HOOKS; ++i) g_hk_uid[i] = -1;
    add_hk(HK_RT_MEMSIZE, 0xb291c959, hk_rt_memsize);
    add_hk(HK_CREATE_RT,  0x207af96b, hk_create_rt);
    add_hk(HK_DESTROY_RT, 0x0b94c50a, hk_destroy_rt);
    add_hk(HK_COLOR_SURF, 0xed0f6e25, hk_color_surf);
    add_hk(HK_CREATE_FP,  0x4ed2e49d, hk_create_fp);
    if (g_cfg.enable_log) {
        add_hk(HK_BEGIN_SCENE, 0x8734ff4e, hk_begin_scene);
        add_hk(HK_END_SCENE,   0xfe300e2f, hk_end_scene);
        add_hk(HK_DRAW,        0xbc059afc, hk_draw);
        add_hk(HK_DRAW_INST,   0x14c4e7d3, hk_draw_inst);
        add_hk(HK_FINISH,      0x0733d8ae, hk_finish);
    } else if (g_cfg.kill_force_load) {
        add_hk(HK_BEGIN_SCENE, 0x8734ff4e, hk_begin_scene_fload_only);
    }
    if (g_cfg.enable_log) {
        add_hk(HK_DISP_Q,      0xec5c26b5, hk_disp_q);
    }
    if (g_cfg.enable_log || (g_cfg.fps_cap > 0 && g_cfg.fps_cap < 60)) {
        add_hk(HK_WAIT_SETFB,  0x814c90af, hk_wait_setfb);
    }
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize argc, const void *args) {
    (void)argc; (void)args;
    for (int i = 0; i < VLENS_MAX_HOOKS; ++i) {
        if (g_hk_uid[i] >= 0) {
            taiHookRelease(g_hk_uid[i], g_hk_ref[i]);
            g_hk_uid[i] = -1;
        }
    }
    __atomic_store_n(&g_log_stop, 1, __ATOMIC_RELEASE);
    if (g_log_sema >= 0) sceKernelSignalSema(g_log_sema, 1);
    if (g_log_tid >= 0) {
        sceKernelWaitThreadEnd(g_log_tid, NULL, NULL);
        sceKernelDeleteThread(g_log_tid);
        g_log_tid = -1;
    }
    if (g_log_sema >= 0) {
        sceKernelDeleteSema(g_log_sema);
        g_log_sema = -1;
    }
    if (g_log_fd >= 0) {
        sceIoClose(g_log_fd);
        g_log_fd = -1;
    }
    if (g_mtx_ready) {
        sceKernelDeleteLwMutex(&g_mtx);
        g_mtx_ready = 0;
    }
    return SCE_KERNEL_STOP_SUCCESS;
}
