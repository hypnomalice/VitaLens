# VitaLens Quickstart for Billy Hatcher (`K:\BillyHatcher--QilinRecomp`)

`VitaLens` v1.0.0 is installed directly into your WSL VitaSDK (`/home/sophie/.cache/nier-vita/agent-standard-2026.08/vitasdk`) and ready for `find_package(VitaLens REQUIRED)`.

## 1. Wire CMake (`billyhatcher/billyhatcher_vita.cmake`)

Add right next to `find_package(VitaInput REQUIRED)`:
```cmake
find_package(VitaLens REQUIRED)
```
Link `VitaLens::VitaLens` into `billy_vita_runtime`, and after `add_executable(billyhatcher_vita ...)`:
```cmake
set(VITALENS_PGO "OFF" CACHE STRING "OFF, GENERATE, or USE")
vitalens_harden_target(billyhatcher_vita MAX_PT_LOAD_MIB 46)
vitalens_enable_pgo(
    EXE_TARGET billyhatcher_vita
    TARGETS qilin_rt billy_vita_runtime billyhatcher_vita
    EXCLUDE_REGEX "(main_vita|vita_host)\\.cpp$"
)
```

## 2. Instrument `main_vita.cpp` + `renderer_vita.cpp` (~15 lines)

```cpp
#include <vitalens/vitalens.h>

// At boot in main_vita.cpp:
VlensDesc vld;
vlens_desc_defaults(&vld);
vld.app_name               = "billyhatcher";
vld.log_dir                = "ux0:data/qilin/billy/vitalens";
vld.report_interval_frames = 120;
vld.watchdog_timeout_ms    = 4000;
vlens_init(&vld);

// Optional: sample Billy's current lifted PPC LR/PC at 250us on Core 2!
// vlens_sampler_start(250, my_ppc_pc_cb, cpu_ctx);
```

In `renderer_vita.cpp` per frame:
- `vlens_frame_begin()` at start of frame
- Wrap `KeptGeometry` / CPU vertex packing / `VitaGCX` submit with `vlens_zone_begin("cpu_pack")` / `vlens_zone_end()`
- Measure `vgxm_end_frame()` GPU wait (`vlens_mark_gpu_wait_us(...)`) and pass `vgxm_get_stats()` draw/pass counts into `vlens_record_gpu_frame(...)`
- `vlens_frame_end()` at frame end
- At steady Morning Land gameplay (e.g. frame 600), call `vlens_pgo_checkpoint(1)` (safe no-op unless built with `-DVITALENS_PGO=GENERATE`!)

## 3. Run Turnkey PGO + Analyze on PC

```bash
# 1. Build PGO-GENERATE VPK, run Morning Land on Vita -> writes ux0:data/qilin/billy/vitalens/pgo/001.gcov
cmake ... -DVITALENS_PGO=GENERATE

# 2. Pull logs + PGO snapshot via vita-agent, then merge & restore GCC 15.2 OBJECT_SUMMARY:
python3 /mnt/k/VitaLens/tools/vitalens_host.py pgo-finish \
    <build_dir>/vitalens-pgo-data 001.gcov \
    --merge-tool $VITASDK/bin/arm-vita-eabi-gcov-tool

# 3. Rebuild PGO-USE VPK (+15-30% CPU boost on lifted PPC + GCX hotpaths):
cmake ... -DVITALENS_PGO=USE

# 4. Analyze frame/zone/RAM/PC bottlenecks:
python3 /mnt/k/VitaLens/tools/vitalens_host.py analyze vitalens.log --elf <build_dir>/billyhatcher_vita
```

## 4. Zero-Recompile Alternative (`vitalens.suprx`)
Drop `vitalens.suprx` under `*BHGE00001` in `tai/config.txt` to inspect every `SceGxm` render pass, `FORCE_LOAD`/`FORCE_STORE` flag, draw/index count, `gxmFinish` wait, and `USER_RW`/`CDRAM`/`PHYCONT` free KiB immediately without touching Billy Hatcher's code.
