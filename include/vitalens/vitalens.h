/* SPDX-License-Identifier: MIT */
#ifndef VITALENS_VITALENS_H
#define VITALENS_VITALENS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VITALENS_VERSION_MAJOR 1
#define VITALENS_VERSION_MINOR 0
#define VITALENS_VERSION_PATCH 0

#define VLENS_MAX_ZONES        32u
#define VLENS_MAX_STACK_DEPTH  16u
#define VLENS_MAX_CUSTOM_POOLS 16u
#define VLENS_MAX_PC_BUCKETS   2048u

typedef enum VlensResult {
    VLENS_OK = 0,
    VLENS_ERR_INVALID_ARG = -1,
    VLENS_ERR_NOT_INIT    = -2,
    VLENS_ERR_IO          = -3,
    VLENS_ERR_SYS         = -4,
    VLENS_ERR_NO_MEM      = -5,
    VLENS_ERR_UNSUPPORTED = -6
} VlensResult;

/* Optional callback for static recompilations (GC/PS2/etc.) to sample guest PC/LR. */
typedef uint32_t (*VlensGuestPcFn)(void *user);

typedef struct VlensDesc {
    const char *app_name;            /* e.g. "mygame" (default: "app") */
    const char *log_dir;             /* e.g. "ux0:data/VitaLens/mygame" (auto-created) */
    uint32_t    report_interval_frames; /* Auto-flush window report every N frames (0 = manual, default 120) */
    uint32_t    watchdog_timeout_ms; /* 0 = disabled; >0 dumps hang state if no frame_end for N ms */
    uint32_t    low_mem_warn_kib;    /* Warn when USER_RW or CDRAM free drops below KiB (default 8192) */
    bool        enable_file_log;     /* Write structured text log to <log_dir>/vitalens.log */
    bool        enable_stderr;       /* Echo window summaries to stderr */
    bool        enable_mallinfo;     /* Opt-in newlib heap walk via mallinfo() (default: false) */
} VlensDesc;

typedef struct VlensMemSnapshot {
    uint32_t user_free_kib;
    uint32_t cdram_free_kib;
    uint32_t phycont_free_kib;
    uint32_t newlib_arena_kib;
    uint32_t newlib_used_kib;
    uint32_t newlib_free_kib;
    uint32_t min_user_free_kib;
    uint32_t min_cdram_free_kib;
    uint32_t min_phycont_free_kib;
    uint32_t low_mem_warnings;
} VlensMemSnapshot;

typedef struct VlensZoneStats {
    char     name[32];
    uint64_t total_us;
    uint32_t max_us;
    uint32_t calls;
} VlensZoneStats;

typedef struct VlensWindowReport {
    uint64_t total_frames;
    uint32_t window_frames;
    uint32_t window_ms;
    float    fps;
    uint32_t frame_avg_us;
    uint32_t frame_min_us;
    uint32_t frame_max_us;
    uint32_t frame_p95_us;
    uint32_t frames_over_33ms;
    uint32_t frames_over_50ms;
    uint32_t cpu_avg_us;
    uint32_t gpu_wait_avg_us;
    uint32_t vblank_avg_us;
    uint32_t draws_avg;
    uint32_t passes_avg;
    uint32_t vtx_ring_peak_kib;
    uint32_t frag_ring_peak_kib;
    uint32_t zone_count;
    VlensZoneStats zones[VLENS_MAX_ZONES];
    VlensMemSnapshot mem;
} VlensWindowReport;

typedef struct VlensPcHit {
    uint32_t pc;
    uint32_t hits;
} VlensPcHit;

/* Lifecycle */
void        vlens_desc_defaults(VlensDesc *out_desc);
VlensResult vlens_init(const VlensDesc *desc);
void        vlens_shutdown(void);
bool        vlens_is_initialized(void);
uint64_t    vlens_now_us(void);

/* Frame & phase instrumentation (separates CPU logic, GPU wait, and VBlank wait) */
void vlens_frame_begin(void);
void vlens_frame_end(void);
void vlens_mark_gpu_wait_us(uint32_t us);
void vlens_mark_vblank_us(uint32_t us);
void vlens_record_gpu_frame(uint32_t draws, uint32_t passes,
                            uint32_t vtx_ring_kib, uint32_t frag_ring_kib);

/* Hierarchical / named CPU zones (O(1) lookup by registered zone ID, or by string) */
int32_t vlens_zone_register(const char *name);
void    vlens_zone_begin_id(int32_t zone_id);
void    vlens_zone_end_id(int32_t zone_id);
void    vlens_zone_begin(const char *name);
void    vlens_zone_end(void);

/* Memory pool telemetry */
void vlens_mem_sample(VlensMemSnapshot *out_snap);
void vlens_mem_register_pool(const char *name, uint32_t total_kib, uint32_t used_kib);
void vlens_mem_set_mallinfo_enabled(bool enable);

/* Window reporting & flush */
void        vlens_get_last_report(VlensWindowReport *out_report);
VlensResult vlens_flush_report(const char *tag);

/* Low-overhead Core-2 background sampler (guest PC or active zone histogram) */
VlensResult vlens_sampler_start(uint32_t period_us, VlensGuestPcFn guest_pc_fn, void *user);
void        vlens_sampler_stop(void);
uint32_t    vlens_sampler_get_top(VlensPcHit *out_hits, uint32_t max_hits, uint32_t *out_total_samples);
VlensResult vlens_sampler_dump(const char *tag);
void        vlens_sampler_reset(void);

/* Turnkey GCC 15 freestanding PGO checkpoint (compiles to no-op unless VITALENS_PGO_GENERATE=1) */
VlensResult vlens_pgo_checkpoint(uint32_t stage);

/* Unified runtime shader-miss recorder for offline VitaBake / psp2cgc pipelines */
VlensResult vlens_shader_miss_record(uint64_t hash, const char *stage_ext,
                                     const char *source_code, size_t source_len,
                                     const char *meta_comment);

/* Free-form tagged diagnostic note (writes to vitalens.log) */
void vlens_log_note(const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* VITALENS_VITALENS_H */
