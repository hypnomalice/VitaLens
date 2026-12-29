# VitaLens Quickstart

`VitaLens` is a clean-room MIT-licensed PS Vita profiler, split-pool memory monitor, PC sampler, turnkey dual-stage GCC PGO kit, build-hardening CMake module, and optional universal TaiHEN `SceGxm` TBDR inspector (`.suprx`).

## 1. Wire CMake

After installing `VitaLens` into your VitaSDK prefix:
```cmake
find_package(VitaLens REQUIRED)
target_link_libraries(mygame_runtime PRIVATE VitaLens::VitaLens)

set(VITALENS_PGO "OFF" CACHE STRING "OFF, GENERATE, or USE")
vitalens_harden_target(mygame_vita MAX_PT_LOAD_MIB 46)
vitalens_enable_pgo(
    EXE_TARGET mygame_vita
    TARGETS mygame_runtime mygame_vita
    EXCLUDE_REGEX "(main_vita|vita_host)\\.(c|cpp)$"
)
```

## 2. Instrument Your App

```c
#include <vitalens/vitalens.h>

/* At boot: */
VlensDesc vld;
vlens_desc_defaults(&vld);
vld.app_name               = "mygame";
vld.log_dir                = "ux0:data/VitaLens/mygame";
vld.report_interval_frames = 120;
vld.watchdog_timeout_ms    = 4000;
vlens_init(&vld);

/* Optional: sample a custom guest PC callback on Core 2 at 250 us: */
/* vlens_sampler_start(250, my_guest_pc_cb, cpu_ctx); */
```

Per frame:
- Call `vlens_frame_begin()` at the start of each frame.
- Wrap hot CPU sections with `vlens_zone_begin_id()` / `vlens_zone_end_id()` (or `vlens_zone_begin()` / `vlens_zone_end()`).
- Record GPU wait and VBlank wait with `vlens_mark_gpu_wait_us()` / `vlens_mark_vblank_us()` and draw/pass stats with `vlens_record_gpu_frame()`.
- Call `vlens_frame_end()` at frame end.
- During steady gameplay, call `vlens_pgo_checkpoint(1)` (safe no-op unless built with `-DVITALENS_PGO=GENERATE`).

## 3. Run Turnkey PGO & Analyze on PC

```bash
# 1. Build PGO-GENERATE VPK and play a representative workload on Vita
#    -> writes ux0:data/VitaLens/mygame/pgo/001.gcov
cmake ... -DVITALENS_PGO=GENERATE

# 2. Pull logs + PGO snapshot, then merge & restore GCC OBJECT_SUMMARY:
python3 vitalens_host.py pgo-finish \
    <build_dir>/vitalens-pgo-data 001.gcov \
    --merge-tool "$VITASDK/bin/arm-vita-eabi-gcov-tool"

# 3. Rebuild with PGO-USE:
cmake ... -DVITALENS_PGO=USE

# 4. Analyze frame/zone/RAM/PC bottlenecks:
python3 vitalens_host.py analyze vitalens.log --elf <build_dir>/mygame_vita
```

## 4. Zero-Recompile Alternative (`vitalens.suprx`)

Install `vitalens.suprx` under `*<TITLEID>` in `tai/config.txt` to inspect every `SceGxm` render pass, `FORCE_LOAD`/`FORCE_STORE` flag, draw/index count, `gxmFinish` wait, and `USER_RW`/`CDRAM`/`PHYCONT` free KiB without recompiling the target application.
