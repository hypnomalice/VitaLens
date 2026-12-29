/* SPDX-License-Identifier: MIT */
#include "vlens_internal.h"
#if defined(__linux__) || defined(__vita__)
#include <malloc.h>
#endif
#include <stdio.h>
#include <string.h>

void vlens_mem_sample(VlensMemSnapshot *out_snap) {
    VlensMemSnapshot s;
    memset(&s, 0, sizeof(s));

#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (sceKernelGetFreeMemorySize(&info) >= 0) {
        s.user_free_kib    = (uint32_t)(info.size_user / 1024);
        s.cdram_free_kib   = (uint32_t)(info.size_cdram / 1024);
        s.phycont_free_kib = (uint32_t)(info.size_phycont / 1024);
    }
    /* Opt-in mallinfo() (default OFF during live frame flush to avoid full newlib heap walk on Core 0) */
    if (__atomic_load_n(&g_vlens.mallinfo_enabled, __ATOMIC_RELAXED) != 0) {
        struct mallinfo mi = mallinfo();
        s.newlib_arena_kib = (uint32_t)((size_t)mi.arena / 1024u);
        s.newlib_used_kib  = (uint32_t)((size_t)mi.uordblks / 1024u);
        s.newlib_free_kib  = (uint32_t)((size_t)mi.fordblks / 1024u);
    }
#else
    /* Host-only deterministic synthetic values for unit tests */
    s.user_free_kib    = 131072u;
    s.cdram_free_kib   = 65536u;
    s.phycont_free_kib = 16384u;
#endif

    bool emit_warn = false;
    uint64_t warn_frame = 0ull;

    if (vlens_is_initialized()) {
        vlens_mtx_lock(&g_vlens.mtx);
        if (s.user_free_kib    < g_vlens.min_user_free_kib)    g_vlens.min_user_free_kib    = s.user_free_kib;
        if (s.cdram_free_kib   < g_vlens.min_cdram_free_kib)   g_vlens.min_cdram_free_kib   = s.cdram_free_kib;
        if (s.phycont_free_kib < g_vlens.min_phycont_free_kib) g_vlens.min_phycont_free_kib = s.phycont_free_kib;

        uint32_t thresh = g_vlens.desc.low_mem_warn_kib;
        if (thresh > 0u && (s.user_free_kib < thresh || s.cdram_free_kib < thresh)) {
            g_vlens.low_mem_warnings++;
            emit_warn  = true;
            warn_frame = __atomic_load_n(&g_vlens.total_frames, __ATOMIC_ACQUIRE);
        }

        s.min_user_free_kib    = g_vlens.min_user_free_kib;
        s.min_cdram_free_kib   = g_vlens.min_cdram_free_kib;
        s.min_phycont_free_kib = g_vlens.min_phycont_free_kib;
        s.low_mem_warnings     = g_vlens.low_mem_warnings;
        g_vlens.last_mem       = s;
        vlens_mtx_unlock(&g_vlens.mtx);

        if (emit_warn) {
            char msg[192];
            size_t n = vlens_append_fmt(msg, sizeof(msg), 0u,
                "VLENS_WARN kind=low_mem frame=%llu user_free_kib=%u cdram_free_kib=%u phy_free_kib=%u\n",
                (unsigned long long)warn_frame,
                s.user_free_kib, s.cdram_free_kib, s.phycont_free_kib);
            if (n > 0u) vlens_append_log(msg, n);
        }
    }

    if (out_snap) *out_snap = s;
}

void vlens_mem_register_pool(const char *name, uint32_t total_kib, uint32_t used_kib) {
    if (!vlens_is_initialized() || !name || !name[0]) return;
    vlens_mtx_lock(&g_vlens.mtx);
    for (uint32_t i = 0; i < g_vlens.custom_pool_count; ++i) {
        VlensCustomPool *p = &g_vlens.custom_pools[i];
        if (strcmp(p->name, name) == 0) {
            p->total_kib = total_kib;
            p->used_kib  = used_kib;
            if (used_kib > p->peak_kib) p->peak_kib = used_kib;
            vlens_mtx_unlock(&g_vlens.mtx);
            return;
        }
    }
    if (g_vlens.custom_pool_count < VLENS_MAX_CUSTOM_POOLS) {
        VlensCustomPool *p = &g_vlens.custom_pools[g_vlens.custom_pool_count++];
        memset(p, 0, sizeof(*p));
        snprintf(p->name, sizeof(p->name), "%s", name);
        p->total_kib = total_kib;
        p->used_kib  = used_kib;
        p->peak_kib  = used_kib;
    }
    vlens_mtx_unlock(&g_vlens.mtx);
}

void vlens_mem_set_mallinfo_enabled(bool enable) {
    __atomic_store_n(&g_vlens.mallinfo_enabled, enable ? 1 : 0, __ATOMIC_RELEASE);
}
