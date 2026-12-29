/* SPDX-License-Identifier: MIT */
#include "vlens_internal.h"
#include <stdio.h>
#include <string.h>

static void pc_table_record_locked(uint32_t pc) {
    if (pc == 0u) return;
    uint32_t mask = VLENS_MAX_PC_BUCKETS - 1u;
    uint32_t idx  = ((pc >> 2) * 2654435761u) & mask;
    for (uint32_t probe = 0; probe < VLENS_MAX_PC_BUCKETS; ++probe) {
        VlensPcSlot *slot = &g_vlens.pc_table[(idx + probe) & mask];
        if (slot->pc == pc) {
            slot->hits++;
            g_vlens.pc_total_samples++;
            return;
        }
        if (slot->pc == 0u) {
            slot->pc   = pc;
            slot->hits = 1u;
            g_vlens.pc_total_samples++;
            return;
        }
    }
}

static void sampler_thread_body(void) {
    while (!__atomic_load_n(&g_vlens.sampler_stop, __ATOMIC_ACQUIRE)) {
        uint32_t sample_period = 0u;
        uint32_t sample_pc = 0u;

        /* 1. Optional PC / active-zone sampling (synchronized with vlens_sampler_stop) */
        vlens_mtx_lock(&g_vlens.cb_mtx);
        sample_period = g_vlens.sampler_period_us;
        if (sample_period > 0u) {
            VlensGuestPcFn fn = g_vlens.guest_pc_fn;
            void *user        = g_vlens.guest_pc_user;
            if (fn) {
                sample_pc = fn(user) & ~3u;
            } else {
                int32_t z = __atomic_load_n(&g_vlens.active_zone_id, __ATOMIC_ACQUIRE);
                if (z >= 0) sample_pc = 0xF0000000u | (uint32_t)z;
            }
        }
        vlens_mtx_unlock(&g_vlens.cb_mtx);

        if (sample_pc != 0u) {
            vlens_mtx_lock(&g_vlens.mtx);
            pc_table_record_locked(sample_pc);
            vlens_mtx_unlock(&g_vlens.mtx);
        }

        /* 2. Optional hang watchdog */
        uint64_t last_end = __atomic_load_n(&g_vlens.last_frame_end_us, __ATOMIC_ACQUIRE);
        if (g_vlens.desc.watchdog_timeout_ms > 0u && last_end > 0u &&
            !__atomic_load_n(&g_vlens.watchdog_fired, __ATOMIC_ACQUIRE)) {
            uint64_t now = vlens_now_us();
            uint64_t stalled_ms = (now > last_end) ? ((now - last_end) / 1000u) : 0u;
            if (stalled_ms >= g_vlens.desc.watchdog_timeout_ms) {
                __atomic_store_n(&g_vlens.watchdog_fired, 1, __ATOMIC_RELEASE);
                int32_t z = __atomic_load_n(&g_vlens.active_zone_id, __ATOMIC_ACQUIRE);
                char zname[32];
                snprintf(zname, sizeof(zname), "none");
                vlens_mtx_lock(&g_vlens.mtx);
                if (z >= 0 && (uint32_t)z < g_vlens.zone_count) {
                    snprintf(zname, sizeof(zname), "%s", g_vlens.zones[z].name);
                }
                uint32_t pc_samples = g_vlens.pc_total_samples;
                vlens_mtx_unlock(&g_vlens.mtx);

                VlensMemSnapshot snap;
                vlens_mem_sample(&snap);
                uint64_t fr = __atomic_load_n(&g_vlens.total_frames, __ATOMIC_ACQUIRE);
                char msg[320];
                size_t n = vlens_append_fmt(msg, sizeof(msg), 0u,
                    "VLENS_WATCHDOG stalled_ms=%llu frame=%llu active_zone=%s "
                    "user_free_kib=%u cdram_free_kib=%u phy_free_kib=%u\n",
                    (unsigned long long)stalled_ms,
                    (unsigned long long)fr, zname,
                    snap.user_free_kib, snap.cdram_free_kib, snap.phycont_free_kib);
                if (n > 0u) vlens_append_log(msg, n);
                if (pc_samples > 0u) {
                    vlens_sampler_dump("watchdog");
                }
            }
        }

        /* 3. Drain lock-free log ring off the render thread */
        vlens_log_drain();

        uint32_t sleep_us = sample_period ? sample_period : 10000u;
        vlens_sleep_us(sleep_us);
    }
    vlens_log_drain();
}

#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
static int sampler_vita_trampoline(SceSize args, void *argp) {
    (void)args; (void)argp;
    sampler_thread_body();
    return 0;
}
#else
static void *sampler_host_trampoline(void *arg) {
    (void)arg;
    sampler_thread_body();
    return NULL;
}
#endif

static VlensResult ensure_helper_thread(void) {
    if (__atomic_load_n(&g_vlens.sampler_running, __ATOMIC_ACQUIRE)) return VLENS_OK;
    __atomic_store_n(&g_vlens.sampler_stop, 0, __ATOMIC_RELEASE);
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    /* Pin profiler/watchdog thread to Core 2 at normal priority so audio/streaming aren't starved */
    g_vlens.sampler_tid = sceKernelCreateThread("vlens_sampler", sampler_vita_trampoline,
                                                0x10000100, 0x10000, 0,
                                                SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (g_vlens.sampler_tid < 0) return VLENS_ERR_SYS;
    if (sceKernelStartThread(g_vlens.sampler_tid, 0, NULL) < 0) {
        sceKernelDeleteThread(g_vlens.sampler_tid);
        g_vlens.sampler_tid = -1;
        return VLENS_ERR_SYS;
    }
#else
    if (pthread_create(&g_vlens.sampler_tid, NULL, sampler_host_trampoline, NULL) != 0) {
        return VLENS_ERR_SYS;
    }
#endif
    __atomic_store_n(&g_vlens.sampler_running, 1, __ATOMIC_RELEASE);
    return VLENS_OK;
}

void vlens_watchdog_start_if_needed(void) {
    if (g_vlens.desc.watchdog_timeout_ms > 0u ||
        g_vlens.desc.enable_file_log ||
        g_vlens.desc.enable_stderr) {
        ensure_helper_thread();
    }
}

void vlens_watchdog_stop_all(void) {
    if (!__atomic_load_n(&g_vlens.sampler_running, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&g_vlens.sampler_stop, 1, __ATOMIC_RELEASE);
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    if (g_vlens.sampler_tid >= 0) {
        sceKernelWaitThreadEnd(g_vlens.sampler_tid, NULL, NULL);
        sceKernelDeleteThread(g_vlens.sampler_tid);
        g_vlens.sampler_tid = -1;
    }
#else
    pthread_join(g_vlens.sampler_tid, NULL);
#endif
    __atomic_store_n(&g_vlens.sampler_running, 0, __ATOMIC_RELEASE);
}

VlensResult vlens_sampler_start(uint32_t period_us, VlensGuestPcFn guest_pc_fn, void *user) {
    if (!vlens_is_initialized()) return VLENS_ERR_NOT_INIT;
    if (period_us < 100u) period_us = 100u;
    vlens_mtx_lock(&g_vlens.cb_mtx);
    g_vlens.guest_pc_fn       = guest_pc_fn;
    g_vlens.guest_pc_user     = user;
    g_vlens.sampler_period_us = period_us;
    vlens_mtx_unlock(&g_vlens.cb_mtx);
    return ensure_helper_thread();
}

void vlens_sampler_stop(void) {
    if (!vlens_is_initialized()) return;
    /* Acquire cb_mtx so any in-flight guest_pc_fn(user) finishes before returning (prevents UAF) */
    vlens_mtx_lock(&g_vlens.cb_mtx);
    g_vlens.sampler_period_us = 0u;
    g_vlens.guest_pc_fn       = NULL;
    g_vlens.guest_pc_user     = NULL;
    vlens_mtx_unlock(&g_vlens.cb_mtx);
    if (g_vlens.desc.watchdog_timeout_ms == 0u &&
        !g_vlens.desc.enable_file_log &&
        !g_vlens.desc.enable_stderr) {
        vlens_watchdog_stop_all();
    }
}

void vlens_sampler_reset(void) {
    if (!vlens_is_initialized()) return;
    vlens_mtx_lock(&g_vlens.mtx);
    memset(g_vlens.pc_table, 0, sizeof(g_vlens.pc_table));
    g_vlens.pc_total_samples = 0u;
    vlens_mtx_unlock(&g_vlens.mtx);
}

uint32_t vlens_sampler_get_top(VlensPcHit *out_hits, uint32_t max_hits, uint32_t *out_total_samples) {
    if (!vlens_is_initialized()) return 0u;
    vlens_mtx_lock(&g_vlens.mtx);
    if (out_total_samples) *out_total_samples = g_vlens.pc_total_samples;
    if (!out_hits || max_hits == 0u) {
        vlens_mtx_unlock(&g_vlens.mtx);
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0; i < VLENS_MAX_PC_BUCKETS; ++i) {
        if (g_vlens.pc_table[i].pc == 0u) continue;
        VlensPcHit h = { g_vlens.pc_table[i].pc, g_vlens.pc_table[i].hits };
        /* Insertion into descending top-K buffer */
        if (count < max_hits) {
            out_hits[count++] = h;
        } else if (h.hits <= out_hits[count - 1u].hits) {
            continue;
        } else {
            out_hits[count - 1u] = h;
        }
        uint32_t j = count - 1u;
        while (j > 0u && out_hits[j].hits > out_hits[j - 1u].hits) {
            VlensPcHit tmp = out_hits[j - 1u];
            out_hits[j - 1u] = out_hits[j];
            out_hits[j] = tmp;
            j--;
        }
    }
    vlens_mtx_unlock(&g_vlens.mtx);
    return count;
}

VlensResult vlens_sampler_dump(const char *tag) {
    if (!vlens_is_initialized()) return VLENS_ERR_NOT_INIT;
    VlensPcHit top[24];
    uint32_t total = 0u;
    uint32_t n = vlens_sampler_get_top(top, 24u, &total);
    if (total == 0u) return VLENS_OK;

    char buf[2048];
    size_t pos = 0u;
    pos = vlens_append_fmt(buf, sizeof(buf), pos,
        "VLENS_PC_BEGIN tag=%s total=%u buckets=%u\n",
        tag ? tag : "sample", total, n);
    for (uint32_t i = 0; i < n && pos < sizeof(buf) - 96u; ++i) {
        float pct = 100.0f * (float)top[i].hits / (float)total;
        if ((top[i].pc & 0xF0000000u) == 0xF0000000u) {
            uint32_t zid = top[i].pc & 0x0FFFFFFFu;
            char zname[32];
            snprintf(zname, sizeof(zname), "zone");
            vlens_mtx_lock(&g_vlens.mtx);
            if (zid < g_vlens.zone_count) {
                snprintf(zname, sizeof(zname), "%s", g_vlens.zones[zid].name);
            }
            vlens_mtx_unlock(&g_vlens.mtx);
            pos = vlens_append_fmt(buf, sizeof(buf), pos,
                "VLENS_PC rank=%u pc=0x%08X hits=%u pct=%.2f zone=%s\n",
                i + 1u, top[i].pc, top[i].hits, pct, zname);
        } else {
            pos = vlens_append_fmt(buf, sizeof(buf), pos,
                "VLENS_PC rank=%u pc=0x%08X hits=%u pct=%.2f\n",
                i + 1u, top[i].pc, top[i].hits, pct);
        }
    }
    pos = vlens_append_fmt(buf, sizeof(buf), pos, "VLENS_PC_END\n");
    if (pos > 0u) vlens_append_log(buf, pos);
    return VLENS_OK;
}
