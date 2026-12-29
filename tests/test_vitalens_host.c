/* SPDX-License-Identifier: MIT */
#include <vitalens/vitalens.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static uint32_t g_fake_guest_pc = 0x80041234u;

static uint32_t fake_guest_pc_cb(void *user) {
    (void)user;
    return g_fake_guest_pc;
}

static void make_temp_dir(char *buf, size_t cap, const char *name) {
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0]) dir = getenv("TEMP");
    if (!dir || !dir[0]) dir = getenv("TMP");
    if (dir && dir[0]) {
        snprintf(buf, cap, "%s/%s", dir, name);
    } else {
        snprintf(buf, cap, "./%s", name);
    }
}

int main(void) {
    char log_dir[256];
    make_temp_dir(log_dir, sizeof(log_dir), "vitalens_unit_test");

    VlensDesc d;
    vlens_desc_defaults(&d);
    d.app_name               = "unit_test";
    d.log_dir                = log_dir;
    d.report_interval_frames = 10u;
    d.watchdog_timeout_ms    = 0u;
    d.enable_file_log        = true;
    d.enable_stderr          = false;

    CHECK(vlens_init(&d) == VLENS_OK);
    CHECK(vlens_is_initialized());

    int32_t z_cpu = vlens_zone_register("lifted_cpu");
    int32_t z_gx  = vlens_zone_register("gx_pack");
    CHECK(z_cpu >= 0 && z_gx >= 0 && z_cpu != z_gx);

    vlens_mem_register_pool("cdram_tex", 49152u, 12288u);
    CHECK(vlens_sampler_start(50u, fake_guest_pc_cb, NULL) == VLENS_OK); /* tests <100us clamp */

    for (int f = 0; f < 10; ++f) {
        vlens_frame_begin();
        vlens_zone_begin_id(z_cpu);
        /* Unmatched end for inactive zone must not pop z_cpu */
        vlens_zone_end_id(z_gx);
        for (volatile int k = 0; k < 50000; ++k) {}
        vlens_zone_end_id(z_cpu);

        vlens_zone_begin_id(z_gx);
        for (volatile int k = 0; k < 20000; ++k) {}
        vlens_zone_end_id(z_gx);

        vlens_mark_gpu_wait_us(1200u);
        vlens_mark_vblank_us(400u);
        vlens_record_gpu_frame(420u, 3u, 1800u, 450u);
        vlens_frame_end();
    }

    VlensWindowReport rep;
    vlens_get_last_report(&rep);
    CHECK(rep.total_frames == 10u);
    CHECK(rep.window_frames == 10u);
    CHECK(rep.draws_avg == 420u);
    CHECK(rep.passes_avg == 3u);
    CHECK(rep.vtx_ring_peak_kib == 1800u);
    CHECK(rep.gpu_wait_avg_us == 1200u);
    CHECK(rep.vblank_avg_us == 400u);
    CHECK(rep.zone_count == 2u);
    CHECK(rep.zones[0].calls == 10u);
    CHECK(rep.zones[1].calls == 10u);

    /* Wait briefly for sampler ticks */
    uint64_t t0 = vlens_now_us();
    while (vlens_now_us() - t0 < 20000u) {}
    vlens_sampler_stop();

    VlensPcHit hits[8];
    uint32_t total = 0u;
    uint32_t n = vlens_sampler_get_top(hits, 8u, &total);
    CHECK(total > 0u && n >= 1u);
    CHECK(hits[0].pc == 0x80041234u);
    CHECK(vlens_sampler_dump("unit") == VLENS_OK);

    /* Shader miss capture (deduped) */
    const char *cg = "float4 main() : COLOR { return float4(1,0,0,1); }\n";
    CHECK(vlens_shader_miss_record(0x1122334455667788ull, "fp.cg", cg, strlen(cg), "tev=2") == VLENS_OK);
    CHECK(vlens_shader_miss_record(0x1122334455667788ull, "fp.cg", cg, strlen(cg), "tev=2") == VLENS_OK);

    /* PGO checkpoint returns UNSUPPORTED on non-PGO build without crashing */
    CHECK(vlens_pgo_checkpoint(1u) == VLENS_ERR_UNSUPPORTED);

    vlens_shutdown();
    CHECK(!vlens_is_initialized());

    /* Verify re-init resets seen shader hashes cleanly */
    CHECK(vlens_init(&d) == VLENS_OK);
    CHECK(vlens_shader_miss_record(0x1122334455667788ull, "fp.cg", cg, strlen(cg), "reinit") == VLENS_OK);
    vlens_shutdown();

    printf("test_vitalens_host: ALL PASSED (samples=%u, draws_avg=%u)\n", total, rep.draws_avg);
    return 0;
}
