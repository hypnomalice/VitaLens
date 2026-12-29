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
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
typedef SceKernelLwMutexWork VlensMtx;
#endif

#include <stdarg.h>
#include <stdio.h>
#include <vitalens/vitalens.h>

#define VLENS_WIN_HIST_CAP  256u
#define VLENS_LOG_RING_SIZE 16384u
#define VLENS_LOG_RING_MASK (VLENS_LOG_RING_SIZE - 1u)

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
    volatile int      initialized;
    VlensDesc         desc;
    char              app_name[64];
    char              log_dir[256];
    char              log_path[320];
    VlensMtx          mtx;
    VlensMtx          log_mtx;
    VlensMtx          cb_mtx;
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    SceUID            log_fd;
#else
    FILE             *log_fp;
#endif
    /* Lock-free ring buffer for non-blocking log writes drained by Core-2 helper thread */
    char              log_ring[VLENS_LOG_RING_SIZE];
    volatile uint32_t log_w;
    volatile uint32_t log_r;
    volatile int      log_prod_lock;
    volatile int      mallinfo_enabled;

    /* Frame / phase accumulators for current window */
    volatile uint64_t total_frames;
    uint64_t          win_start_us;
    uint64_t          frame_start_us;
    volatile uint64_t last_frame_end_us;
    uint32_t          win_frames;
    uint64_t          win_frame_sum_us;
    uint32_t          win_frame_min_us;
    uint32_t          win_frame_max_us;
    uint32_t          win_over_33ms;
    uint32_t          win_over_50ms;
    uint32_t          win_hist[VLENS_WIN_HIST_CAP];
    uint32_t          win_hist_count;

    uint32_t          cur_gpu_wait_us;
    uint32_t          cur_vblank_us;
    uint64_t          win_cpu_sum_us;
    uint64_t          win_gpu_wait_sum_us;
    uint64_t          win_vblank_sum_us;
    uint64_t          win_draws_sum;
    uint64_t          win_passes_sum;
    uint32_t          win_vtx_ring_peak_kib;
    uint32_t          win_frag_ring_peak_kib;

    /* Zones & active stack */
    VlensZoneEntry    zones[VLENS_MAX_ZONES];
    uint32_t          zone_count;
    int32_t           stack_id[VLENS_MAX_STACK_DEPTH];
    uint64_t          stack_t0[VLENS_MAX_STACK_DEPTH];
    uint32_t          stack_depth;
    volatile int32_t  active_zone_id;

    /* Memory watermarks */
    VlensMemSnapshot  last_mem;
    uint32_t          min_user_free_kib;
    uint32_t          min_cdram_free_kib;
    uint32_t          min_phycont_free_kib;
    uint32_t          low_mem_warnings;
    VlensCustomPool   custom_pools[VLENS_MAX_CUSTOM_POOLS];
    uint32_t          custom_pool_count;

    /* Last completed window report */
    VlensWindowReport last_report;

    /* Background sampler / watchdog */
    volatile int      sampler_running;
    volatile int      sampler_stop;
    uint32_t          sampler_period_us;
    VlensGuestPcFn    guest_pc_fn;
    void             *guest_pc_user;
    volatile int      watchdog_fired;
    VlensPcSlot       pc_table[VLENS_MAX_PC_BUCKETS];
    uint32_t          pc_total_samples;
#if defined(__vita__) && !defined(VITALENS_HOST_ONLY)
    SceUID            sampler_tid;
#else
    pthread_t         sampler_tid;
#endif
} VlensState;

extern VlensState g_vlens;

static inline size_t vlens_append_fmt(char *buf, size_t cap, size_t pos, const char *fmt, ...) {
    if (!buf || cap == 0u) return 0u;
    if (pos >= cap - 1u) return cap - 1u;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + pos, cap - pos, fmt, ap);
    va_end(ap);
    if (n <= 0) return pos;
    size_t rem = (cap - 1u) - pos;
    return pos + ((size_t)n < rem ? (size_t)n : rem);
}

void vlens_mtx_init(VlensMtx *m);
void vlens_mtx_destroy(VlensMtx *m);
void vlens_mtx_lock(VlensMtx *m);
void vlens_mtx_unlock(VlensMtx *m);
void vlens_sleep_us(uint32_t us);
void vlens_mkdir_p(const char *path);
void vlens_append_log(const char *text, size_t len);
void vlens_log_drain(void);
void vlens_watchdog_start_if_needed(void);
void vlens_watchdog_stop_all(void);
void vlens_shader_miss_reset(void);

#endif /* VITALENS_INTERNAL_H */
