/* SPDX-License-Identifier: MIT */
#include "vlens_internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VlensState g_vlens;

/* =========================================================================
 * Platform Primitives
 * ========================================================================= */

uint64_t vlens_now_us(void) {
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
#endif
}

void vlens_sleep_us(uint32_t us) {
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    sceKernelDelayThread(us);
#else
    struct timespec ts;
    ts.tv_sec  = (time_t)(us / 1000000u);
    ts.tv_nsec = (long)(us % 1000000u) * 1000l;
    nanosleep(&ts, NULL);
#endif
}

void vlens_mtx_init(VlensMtx *m) {
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    sceKernelCreateLwMutex(m, "vlens_mtx", 0, 0, NULL);
#else
    pthread_mutex_init(m, NULL);
#endif
}

void vlens_mtx_destroy(VlensMtx *m) {
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    sceKernelDeleteLwMutex(m);
#else
    pthread_mutex_destroy(m);
#endif
}

void vlens_mtx_lock(VlensMtx *m) {
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    sceKernelLockLwMutex(m, 1, NULL);
#else
    pthread_mutex_lock(m);
#endif
}

void vlens_mtx_unlock(VlensMtx *m) {
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    sceKernelUnlockLwMutex(m, 1);
#else
    pthread_mutex_unlock(m);
#endif
}

void vlens_mkdir_p(const char *path) {
    if (!path || !path[0]) return;
    char tmp[320];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    for (size_t i = 1; i < len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            /* Skip Vita device prefix like "ux0:" */
            if (i > 0 && tmp[i - 1] == ':') continue;
            char saved = tmp[i];
            tmp[i] = '\0';
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
            sceIoMkdir(tmp, 0777);
#else
            mkdir(tmp, 0755);
#endif
            tmp[i] = saved;
        }
    }
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    sceIoMkdir(tmp, 0777);
#else
    mkdir(tmp, 0755);
#endif
}

void vlens_append_log(const char *text, size_t len) {
    if (!text || len == 0u) return;
    if (g_vlens.desc.enable_stderr) {
        fwrite(text, 1, len, stderr);
        fflush(stderr);
    }
    if (!g_vlens.desc.enable_file_log || !g_vlens.log_path[0]) return;
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    SceUID fd = sceIoOpen(g_vlens.log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    if (fd >= 0) {
        sceIoWrite(fd, text, (SceSize)len);
        sceIoClose(fd);
    }
#else
    FILE *fp = fopen(g_vlens.log_path, "ab");
    if (fp) {
        fwrite(text, 1, len, fp);
        fclose(fp);
    }
#endif
}

/* =========================================================================
 * Lifecycle
 * ========================================================================= */

void vlens_desc_defaults(VlensDesc *out_desc) {
    if (!out_desc) return;
    memset(out_desc, 0, sizeof(*out_desc));
    out_desc->app_name               = "app";
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    out_desc->log_dir                = "ux0:data/VitaLens";
#else
    out_desc->log_dir                = "./vitalens_out";
#endif
    out_desc->report_interval_frames = 120u;
    out_desc->watchdog_timeout_ms    = 0u;
    out_desc->low_mem_warn_kib       = 8192u;
    out_desc->enable_file_log        = true;
    out_desc->enable_stderr          = false;
}

VlensResult vlens_init(const VlensDesc *desc) {
    if (g_vlens.initialized) vlens_shutdown();
    memset(&g_vlens, 0, sizeof(g_vlens));

    VlensDesc d;
    if (desc) d = *desc;
    else vlens_desc_defaults(&d);

    g_vlens.desc = d;
    snprintf(g_vlens.app_name, sizeof(g_vlens.app_name), "%s",
             (d.app_name && d.app_name[0]) ? d.app_name : "app");
    snprintf(g_vlens.log_dir, sizeof(g_vlens.log_dir), "%s",
             (d.log_dir && d.log_dir[0]) ? d.log_dir : "ux0:data/VitaLens");
    snprintf(g_vlens.log_path, sizeof(g_vlens.log_path), "%s/vitalens.log", g_vlens.log_dir);

    vlens_mtx_init(&g_vlens.mtx);
    g_vlens.win_frame_min_us     = 0xFFFFFFFFu;
    g_vlens.min_user_free_kib    = 0xFFFFFFFFu;
    g_vlens.min_cdram_free_kib   = 0xFFFFFFFFu;
    g_vlens.min_phycont_free_kib = 0xFFFFFFFFu;
    g_vlens.active_zone_id       = -1;
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    g_vlens.sampler_tid          = -1;
#endif

    if (d.enable_file_log) {
        vlens_mkdir_p(g_vlens.log_dir);
        /* Truncate previous session log cleanly */
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
        SceUID fd = sceIoOpen(g_vlens.log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (fd >= 0) sceIoClose(fd);
#else
        FILE *fp = fopen(g_vlens.log_path, "wb");
        if (fp) fclose(fp);
#endif
    }

    g_vlens.win_start_us = vlens_now_us();
    g_vlens.initialized  = true;

    VlensMemSnapshot boot_mem;
    vlens_mem_sample(&boot_mem);

    char hdr[320];
    int n = snprintf(hdr, sizeof(hdr),
        "VLENS_INIT version=%u.%u.%u app=%s interval=%u watchdog_ms=%u "
        "boot_user_kib=%u boot_cdram_kib=%u boot_phy_kib=%u\n",
        VITALENS_VERSION_MAJOR, VITALENS_VERSION_MINOR, VITALENS_VERSION_PATCH,
        g_vlens.app_name, d.report_interval_frames, d.watchdog_timeout_ms,
        boot_mem.user_free_kib, boot_mem.cdram_free_kib, boot_mem.phycont_free_kib);
    if (n > 0) vlens_append_log(hdr, (size_t)n);

    vlens_watchdog_start_if_needed();
    return VLENS_OK;
}

void vlens_shutdown(void) {
    if (!g_vlens.initialized) return;
    vlens_watchdog_stop_all();
    if (g_vlens.win_frames > 0u) {
        vlens_flush_report("shutdown");
    }
    if (g_vlens.pc_total_samples > 0u) {
        vlens_sampler_dump("shutdown");
    }
    vlens_mtx_destroy(&g_vlens.mtx);
    g_vlens.initialized = false;
}

bool vlens_is_initialized(void) {
    return g_vlens.initialized;
}

/* =========================================================================
 * Frame & Zone Instrumentation
 * ========================================================================= */

void vlens_frame_begin(void) {
    if (!g_vlens.initialized) return;
    g_vlens.frame_start_us  = vlens_now_us();
    g_vlens.cur_gpu_wait_us = 0u;
    g_vlens.cur_vblank_us   = 0u;
}

void vlens_mark_gpu_wait_us(uint32_t us) {
    if (!g_vlens.initialized) return;
    g_vlens.cur_gpu_wait_us += us;
}

void vlens_mark_vblank_us(uint32_t us) {
    if (!g_vlens.initialized) return;
    g_vlens.cur_vblank_us += us;
}

void vlens_record_gpu_frame(uint32_t draws, uint32_t passes,
                            uint32_t vtx_ring_kib, uint32_t frag_ring_kib) {
    if (!g_vlens.initialized) return;
    g_vlens.win_draws_sum  += draws;
    g_vlens.win_passes_sum += passes;
    if (vtx_ring_kib  > g_vlens.win_vtx_ring_peak_kib)  g_vlens.win_vtx_ring_peak_kib  = vtx_ring_kib;
    if (frag_ring_kib > g_vlens.win_frag_ring_peak_kib) g_vlens.win_frag_ring_peak_kib = frag_ring_kib;
}

void vlens_frame_end(void) {
    if (!g_vlens.initialized) return;
    uint64_t now = vlens_now_us();
    uint32_t ft  = (g_vlens.frame_start_us > 0u && now >= g_vlens.frame_start_us)
                 ? (uint32_t)(now - g_vlens.frame_start_us)
                 : 0u;

    uint32_t wait_total = g_vlens.cur_gpu_wait_us + g_vlens.cur_vblank_us;
    uint32_t cpu_us     = (ft > wait_total) ? (ft - wait_total) : 0u;

    g_vlens.last_frame_end_us = now;
    g_vlens.watchdog_fired    = false;
    g_vlens.total_frames++;
    g_vlens.win_frames++;
    g_vlens.win_frame_sum_us    += ft;
    g_vlens.win_cpu_sum_us      += cpu_us;
    g_vlens.win_gpu_wait_sum_us += g_vlens.cur_gpu_wait_us;
    g_vlens.win_vblank_sum_us   += g_vlens.cur_vblank_us;

    if (ft < g_vlens.win_frame_min_us) g_vlens.win_frame_min_us = ft;
    if (ft > g_vlens.win_frame_max_us) g_vlens.win_frame_max_us = ft;
    if (ft > 33333u) g_vlens.win_over_33ms++;
    if (ft > 50000u) g_vlens.win_over_50ms++;

    if (g_vlens.win_hist_count < VLENS_WIN_HIST_CAP) {
        g_vlens.win_hist[g_vlens.win_hist_count++] = ft;
    } else {
        g_vlens.win_hist[g_vlens.win_frames % VLENS_WIN_HIST_CAP] = ft;
    }

    if (g_vlens.desc.report_interval_frames > 0u &&
        g_vlens.win_frames >= g_vlens.desc.report_interval_frames) {
        vlens_flush_report("window");
    }
}

int32_t vlens_zone_register(const char *name) {
    if (!g_vlens.initialized || !name || !name[0]) return -1;
    for (uint32_t i = 0; i < g_vlens.zone_count; ++i) {
        if (strcmp(g_vlens.zones[i].name, name) == 0) return (int32_t)i;
    }
    if (g_vlens.zone_count >= VLENS_MAX_ZONES) return -1;
    uint32_t idx = g_vlens.zone_count++;
    memset(&g_vlens.zones[idx], 0, sizeof(g_vlens.zones[idx]));
    snprintf(g_vlens.zones[idx].name, sizeof(g_vlens.zones[idx].name), "%s", name);
    return (int32_t)idx;
}

void vlens_zone_begin_id(int32_t zone_id) {
    if (!g_vlens.initialized || zone_id < 0 || (uint32_t)zone_id >= g_vlens.zone_count) return;
    if (g_vlens.stack_depth >= VLENS_MAX_STACK_DEPTH) return;
    uint32_t d = g_vlens.stack_depth++;
    g_vlens.stack_id[d]   = zone_id;
    g_vlens.stack_t0[d]   = vlens_now_us();
    g_vlens.active_zone_id = zone_id;
}

void vlens_zone_end_id(int32_t zone_id) {
    if (!g_vlens.initialized || g_vlens.stack_depth == 0u) return;
    uint64_t now = vlens_now_us();
    uint32_t d   = --g_vlens.stack_depth;
    int32_t  id  = (zone_id >= 0) ? zone_id : g_vlens.stack_id[d];
    uint32_t dt  = (now >= g_vlens.stack_t0[d]) ? (uint32_t)(now - g_vlens.stack_t0[d]) : 0u;
    if (id >= 0 && (uint32_t)id < g_vlens.zone_count) {
        VlensZoneEntry *z = &g_vlens.zones[id];
        z->total_us += dt;
        z->calls++;
        if (dt > z->max_us) z->max_us = dt;
    }
    g_vlens.active_zone_id = (g_vlens.stack_depth > 0u)
                           ? g_vlens.stack_id[g_vlens.stack_depth - 1u]
                           : -1;
}

void vlens_zone_begin(const char *name) {
    int32_t id = vlens_zone_register(name);
    if (id >= 0) vlens_zone_begin_id(id);
}

void vlens_zone_end(void) {
    vlens_zone_end_id(-1);
}

/* =========================================================================
 * Window Flush & Report Formatting
 * ========================================================================= */

static uint32_t compute_p95_u32(const uint32_t *vals, uint32_t count) {
    if (!vals || count == 0u) return 0u;
    uint32_t tmp[VLENS_WIN_HIST_CAP];
    if (count > VLENS_WIN_HIST_CAP) count = VLENS_WIN_HIST_CAP;
    memcpy(tmp, vals, (size_t)count * sizeof(uint32_t));
    /* Insertion sort (count <= 256) */
    for (uint32_t i = 1u; i < count; ++i) {
        uint32_t key = tmp[i];
        uint32_t j = i;
        while (j > 0u && tmp[j - 1u] > key) {
            tmp[j] = tmp[j - 1u];
            j--;
        }
        tmp[j] = key;
    }
    uint32_t idx = (count * 95u) / 100u;
    if (idx >= count) idx = count - 1u;
    return tmp[idx];
}

VlensResult vlens_flush_report(const char *tag) {
    if (!g_vlens.initialized) return VLENS_ERR_NOT_INIT;
    uint64_t now = vlens_now_us();
    uint64_t elapsed_us = (now > g_vlens.win_start_us) ? (now - g_vlens.win_start_us) : 1u;
    uint32_t wf = g_vlens.win_frames;

    VlensWindowReport r;
    memset(&r, 0, sizeof(r));
    r.total_frames       = g_vlens.total_frames;
    r.window_frames      = wf;
    r.window_ms          = (uint32_t)(elapsed_us / 1000u);
    r.fps                = wf ? (float)((double)wf * 1000000.0 / (double)elapsed_us) : 0.0f;
    r.frame_avg_us       = wf ? (uint32_t)(g_vlens.win_frame_sum_us / wf) : 0u;
    r.frame_min_us       = (g_vlens.win_frame_min_us == 0xFFFFFFFFu) ? 0u : g_vlens.win_frame_min_us;
    r.frame_max_us       = g_vlens.win_frame_max_us;
    r.frame_p95_us       = compute_p95_u32(g_vlens.win_hist, g_vlens.win_hist_count);
    r.frames_over_33ms   = g_vlens.win_over_33ms;
    r.frames_over_50ms   = g_vlens.win_over_50ms;
    r.cpu_avg_us         = wf ? (uint32_t)(g_vlens.win_cpu_sum_us / wf) : 0u;
    r.gpu_wait_avg_us    = wf ? (uint32_t)(g_vlens.win_gpu_wait_sum_us / wf) : 0u;
    r.vblank_avg_us      = wf ? (uint32_t)(g_vlens.win_vblank_sum_us / wf) : 0u;
    r.draws_avg          = wf ? (uint32_t)(g_vlens.win_draws_sum / wf) : 0u;
    r.passes_avg         = wf ? (uint32_t)(g_vlens.win_passes_sum / wf) : 0u;
    r.vtx_ring_peak_kib  = g_vlens.win_vtx_ring_peak_kib;
    r.frag_ring_peak_kib = g_vlens.win_frag_ring_peak_kib;
    r.zone_count         = g_vlens.zone_count;
    for (uint32_t i = 0; i < g_vlens.zone_count; ++i) {
        memcpy(r.zones[i].name, g_vlens.zones[i].name, sizeof(r.zones[i].name));
        r.zones[i].total_us = g_vlens.zones[i].total_us;
        r.zones[i].max_us   = g_vlens.zones[i].max_us;
        r.zones[i].calls    = g_vlens.zones[i].calls;
    }

    vlens_mem_sample(&r.mem);
    g_vlens.last_report = r;

    char buf[4096];
    int pos = 0;
    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
        "VLENS_FRAME tag=%s total=%llu win=%u ms=%u fps=%.2f "
        "avg_us=%u min_us=%u p95_us=%u max_us=%u over33=%u over50=%u "
        "cpu_us=%u gpu_wait_us=%u vblank_us=%u draws=%u passes=%u "
        "vtx_ring_kib=%u frag_ring_kib=%u\n",
        tag ? tag : "window",
        (unsigned long long)r.total_frames, r.window_frames, r.window_ms, r.fps,
        r.frame_avg_us, r.frame_min_us, r.frame_p95_us, r.frame_max_us,
        r.frames_over_33ms, r.frames_over_50ms,
        r.cpu_avg_us, r.gpu_wait_avg_us, r.vblank_avg_us,
        r.draws_avg, r.passes_avg, r.vtx_ring_peak_kib, r.frag_ring_peak_kib);

    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
        "VLENS_MEM user_free_kib=%u min_user_kib=%u cdram_free_kib=%u min_cdram_kib=%u "
        "phy_free_kib=%u min_phy_kib=%u newlib_used_kib=%u newlib_free_kib=%u warns=%u\n",
        r.mem.user_free_kib, r.mem.min_user_free_kib,
        r.mem.cdram_free_kib, r.mem.min_cdram_free_kib,
        r.mem.phycont_free_kib, r.mem.min_phycont_free_kib,
        r.mem.newlib_used_kib, r.mem.newlib_free_kib, r.mem.low_mem_warnings);

    for (uint32_t i = 0; i < r.zone_count && pos < (int)sizeof(buf) - 160; ++i) {
        const VlensZoneStats *z = &r.zones[i];
        if (z->calls == 0u) continue;
        uint32_t per_frame = wf ? (uint32_t)(z->total_us / wf) : 0u;
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
            "VLENS_ZONE name=%s avg_frame_us=%u max_us=%u calls=%u total_us=%llu\n",
            z->name, per_frame, z->max_us, z->calls, (unsigned long long)z->total_us);
    }

    for (uint32_t i = 0; i < g_vlens.custom_pool_count && pos < (int)sizeof(buf) - 128; ++i) {
        const VlensCustomPool *p = &g_vlens.custom_pools[i];
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
            "VLENS_POOL name=%s used_kib=%u peak_kib=%u total_kib=%u\n",
            p->name, p->used_kib, p->peak_kib, p->total_kib);
    }

    if (pos > 0) vlens_append_log(buf, (size_t)pos);

    /* Reset window accumulators */
    g_vlens.win_start_us           = now;
    g_vlens.win_frames             = 0u;
    g_vlens.win_frame_sum_us       = 0u;
    g_vlens.win_frame_min_us       = 0xFFFFFFFFu;
    g_vlens.win_frame_max_us       = 0u;
    g_vlens.win_over_33ms          = 0u;
    g_vlens.win_over_50ms          = 0u;
    g_vlens.win_hist_count         = 0u;
    g_vlens.win_cpu_sum_us         = 0u;
    g_vlens.win_gpu_wait_sum_us    = 0u;
    g_vlens.win_vblank_sum_us      = 0u;
    g_vlens.win_draws_sum          = 0u;
    g_vlens.win_passes_sum         = 0u;
    g_vlens.win_vtx_ring_peak_kib  = 0u;
    g_vlens.win_frag_ring_peak_kib = 0u;
    for (uint32_t i = 0; i < g_vlens.zone_count; ++i) {
        g_vlens.zones[i].total_us = 0u;
        g_vlens.zones[i].max_us   = 0u;
        g_vlens.zones[i].calls    = 0u;
    }

    return VLENS_OK;
}

void vlens_get_last_report(VlensWindowReport *out_report) {
    if (!out_report) return;
    if (!g_vlens.initialized) {
        memset(out_report, 0, sizeof(*out_report));
        return;
    }
    *out_report = g_vlens.last_report;
}

void vlens_log_note(const char *fmt, ...) {
    if (!g_vlens.initialized || !fmt) return;
    char body[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    char line[600];
    int n = snprintf(line, sizeof(line), "VLENS_NOTE frame=%llu msg=%s\n",
                     (unsigned long long)g_vlens.total_frames, body);
    if (n > 0) vlens_append_log(line, (size_t)n);
}
