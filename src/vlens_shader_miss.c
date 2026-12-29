/* SPDX-License-Identifier: MIT */
#include "vlens_internal.h"
#include <stdio.h>
#include <string.h>

#define VLENS_SHADER_SEEN_CAP 512u

static uint64_t g_seen_hashes[VLENS_SHADER_SEEN_CAP];
static uint32_t g_seen_count = 0u;

static bool shader_already_seen(uint64_t hash) {
    for (uint32_t i = 0; i < g_seen_count; ++i) {
        if (g_seen_hashes[i] == hash) return true;
    }
    if (g_seen_count < VLENS_SHADER_SEEN_CAP) {
        g_seen_hashes[g_seen_count++] = hash;
    }
    return false;
}

VlensResult vlens_shader_miss_record(uint64_t hash, const char *stage_ext,
                                     const char *source_code, size_t source_len,
                                     const char *meta_comment) {
    if (!g_vlens.initialized) return VLENS_ERR_NOT_INIT;
    if (!source_code || source_len == 0u) return VLENS_ERR_INVALID_ARG;

    vlens_mtx_lock(&g_vlens.mtx);
    bool dup = shader_already_seen(hash);
    vlens_mtx_unlock(&g_vlens.mtx);
    if (dup) return VLENS_OK;

    const char *ext = (stage_ext && stage_ext[0]) ? stage_ext : "cg";
    char sh_dir[320], sh_path[384], man_path[384];
    snprintf(sh_dir, sizeof(sh_dir), "%s/shaders", g_vlens.log_dir);
    vlens_mkdir_p(sh_dir);
    snprintf(sh_path,  sizeof(sh_path),  "%s/%016llx.%s", sh_dir, (unsigned long long)hash, ext);
    snprintf(man_path, sizeof(man_path), "%s/manifest.tsv", sh_dir);

    FILE *fp = fopen(sh_path, "wb");
    if (!fp) return VLENS_ERR_IO;
    size_t written = fwrite(source_code, 1, source_len, fp);
    fclose(fp);
    if (written != source_len) return VLENS_ERR_IO;

    FILE *mf = fopen(man_path, "ab");
    if (mf) {
        fprintf(mf, "%016llx\t%s\t%u\t%s\n",
                (unsigned long long)hash, ext, (unsigned)source_len,
                meta_comment ? meta_comment : "");
        fclose(mf);
    }

    char msg[256];
    int n = snprintf(msg, sizeof(msg),
        "VLENS_SHADER_MISS hash=%016llx ext=%s bytes=%u meta=%s\n",
        (unsigned long long)hash, ext, (unsigned)source_len,
        meta_comment ? meta_comment : "");
    if (n > 0) vlens_append_log(msg, (size_t)n);
    return VLENS_OK;
}
