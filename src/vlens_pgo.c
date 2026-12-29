/* SPDX-License-Identifier: MIT */
#include "vlens_internal.h"
#include <stdio.h>
#include <stdlib.h>

/* Weak references so libVitaLens.a works both WITH and WITHOUT -DVITALENS_PGO=GENERATE */
struct gcov_info;

extern void __gcov_info_to_gcda(const struct gcov_info *,
                                void (*)(const char *, void *),
                                void (*)(const void *, unsigned, void *),
                                void *(*)(unsigned, void *),
                                void *) __attribute__((weak));
extern void __gcov_filename_to_gcfn(const char *,
                                    void (*)(const void *, unsigned, void *),
                                    void *) __attribute__((weak));

extern const struct gcov_info *const __gcov_info_start[] __attribute__((weak));
extern const struct gcov_info *const __gcov_info_end[]   __attribute__((weak));

typedef struct VlensPgoStream {
    FILE    *file;
    unsigned bytes;
    int      failed;
} VlensPgoStream;

static void pgo_write(const void *data, unsigned bytes, void *ctx) {
    VlensPgoStream *s = (VlensPgoStream *)ctx;
    if (s->failed) return;
    if (fwrite(data, 1, bytes, s->file) != bytes) s->failed = 1;
    else s->bytes += bytes;
}

static void pgo_filename(const char *name, void *ctx) {
    if (__gcov_filename_to_gcfn) {
        __gcov_filename_to_gcfn(name, pgo_write, ctx);
    }
}

static void *pgo_alloc(unsigned bytes, void *ctx) {
    (void)ctx;
    return malloc(bytes);
}

VlensResult vlens_pgo_checkpoint(uint32_t stage) {
    if (!g_vlens.initialized) return VLENS_ERR_NOT_INIT;
    const void *p_start = (const void *)__gcov_info_start;
    const void *p_end   = (const void *)__gcov_info_end;
    if (!__gcov_info_to_gcda || !__gcov_filename_to_gcfn ||
        !p_start || !p_end || p_start == p_end) {
        return VLENS_ERR_UNSUPPORTED;
    }

    char pgo_dir[320], final_path[384], part_path[384];
    snprintf(pgo_dir, sizeof(pgo_dir), "%s/pgo", g_vlens.log_dir);
    vlens_mkdir_p(pgo_dir);
    snprintf(final_path, sizeof(final_path), "%s/%03u.gcov", pgo_dir, stage);
    snprintf(part_path,  sizeof(part_path),  "%s/%03u.partial", pgo_dir, stage);

    VlensPgoStream s = { .file = fopen(part_path, "wb"), .bytes = 0u, .failed = 0 };
    unsigned objects = 0u;
    if (s.file) {
        static char io_buf[32 * 1024];
        setvbuf(s.file, io_buf, _IOFBF, sizeof(io_buf));
        for (const struct gcov_info *const *info = __gcov_info_start;
             info != __gcov_info_end && !s.failed; ++info) {
            __gcov_info_to_gcda(*info, pgo_filename, pgo_write, pgo_alloc, &s);
            ++objects;
        }
        if (fclose(s.file) != 0 || s.bytes == 0u) s.failed = 1;
        if (!s.failed && rename(part_path, final_path) != 0) s.failed = 1;
    } else {
        s.failed = 1;
    }
    if (s.failed) remove(part_path);

    char msg[256];
    int n = snprintf(msg, sizeof(msg),
        "VLENS_PGO stage=%u objects=%u bytes=%u status=%s path=%s\n",
        stage, objects, s.bytes, s.failed ? "failed" : "ready", final_path);
    if (n > 0) vlens_append_log(msg, (size_t)n);
    return s.failed ? VLENS_ERR_IO : VLENS_OK;
}
