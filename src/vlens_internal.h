/* SPDX-License-Identifier: MIT */
#ifndef VITALENS_INTERNAL_H
#define VITALENS_INTERNAL_H

#if defined(VITALENS_HOST_ONLY) || !defined(__vita__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
typedef pthread_mutex_t VlensMtx;
#else
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
typedef SceKernelLwMutexWork VlensMtx;
#endif

#include <vitalens/vitalens.h>

#define VLENS_WIN_HIST_CAP 256u

typedef struct VlensCustomPool {
    char     name[32];
    uint32_t total_kib;
    uint32_t used_kib;
    uint32_t peak_kib;
} VlensCustomPool;

typedef struct VlensZoneEntry {
    char     name[32];
    uint64_t total_us;
    uint32_t max_us;
    uint32_t calls;
} VlensZoneEntry;

typedef struct VlensPcSlot {
    uint32_t pc;
    uint32_t hits;
} VlensPcSlot;

typedef struct VlensState {
    bool             initialized;
    VlensDesc        desc;
    char             app_name[64];
    char             log_dir[256];
    char             log_path[320];
    VlensMtx         mtx;

    /* Frame / phase accumulators for current window */
    uint64_t         total_frames;
    uint64_t         win_start_us;
    uint64_t         frame_start_us;
    volatile uint64_t last_frame_end_us;
    uint32_t         win_frames;
    uint64_t         win_frame_sum_us;
    uint32_t         win_frame_min_us;
    uint32_t         win_frame_max_us;
    uint32_t         win_over_33ms;
    uint32_t         win_over_50ms;
    uint32_t         win_hist[VLENS_WIN_HIST_CAP];
    uint32_t         win_hist_count;

    uint32_t         cur_gpu_wait_us;
    uint32_t         cur_vblank_us;
    uint64_t         win_cpu_sum_us;
    uint64_t         win_gpu_wait_sum_us;
    uint64_t         win_vblank_sum_us;
    uint64_t         win_draws_sum;
    uint64_t         win_passes_sum;
    uint32_t         win_vtx_ring_peak_kib;
    uint32_t         win_frag_ring_peak_kib;

    /* Zones & active stack */
    VlensZoneEntry   zones[VLENS_MAX_ZONES];
    uint32_t         zone_count;
    int32_t          stack_id[VLENS_MAX_STACK_DEPTH];
    uint64_t         stack_t0[VLENS_MAX_STACK_DEPTH];
    uint32_t         stack_depth;
    volatile int32_t active_zone_id;

    /* Memory watermarks */
    VlensMemSnapshot last_mem;
    uint32_t         min_user_free_kib;
    uint32_t         min_cdram_free_kib;
    uint32_t         min_phycont_free_kib;
    uint32_t         low_mem_warnings;
    VlensCustomPool  custom_pools[VLENS_MAX_CUSTOM_POOLS];
    uint32_t         custom_pool_count;

    /* Last completed window report */
    VlensWindowReport last_report;

    /* Background sampler / watchdog */
    volatile bool    sampler_running;
    volatile bool    sampler_stop;
    uint32_t         sampler_period_us;
    VlensGuestPcFn   guest_pc_fn;
    void            *guest_pc_user;
    bool             watchdog_fired;
    VlensPcSlot      pc_table[VLENS_MAX_PC_BUCKETS];
    uint32_t         pc_total_samples;
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    SceUID           sampler_tid;
#else
    pthread_t        sampler_tid;
#endif
} VlensState;

extern VlensState g_vlens;

void vlens_mtx_init(VlensMtx *m);
void vlens_mtx_destroy(VlensMtx *m);
void vlens_mtx_lock(VlensMtx *m);
void vlens_mtx_unlock(VlensMtx *m);
void vlens_sleep_us(uint32_t us);
void vlens_mkdir_p(const char *path);
void vlens_append_log(const char *text, size_t len);
void vlens_watchdog_start_if_needed(void);
void vlens_watchdog_stop_all(void);

#endif /* VITALENS_INTERNAL_H */
