# VitaLens

Clean-room **MIT** PS Vita performance profiler, split-pool memory monitor, guest/host PC sampler, turnkey dual-stage GCC PGO kit, build-hardening CMake module, and optional universal TaiHEN `SceGxm` TBDR inspector (`.suprx`).

## Components

1. **`libVitaLens.a` (Zero-Plugin Runtime C11 Library):**
   - Exact frame-phase split (`CPU` vs. `GPU wait` vs. `VBlank`) + `p95` / `>33ms` / `>50ms` spike counts.
   - Named CPU zones (`vlens_zone_begin_id` / `vlens_zone_end_id`).
   - Split-pool memory watermarks (`USER_RW`, `CDRAM`, `PHYCONT`, `newlib` heap + custom pools + low-mem warnings).
   - Core-2 background **PC / Guest-PC sampler** (`vlens_sampler_start`) and **hang watchdog**.
   - Weak-symbol **GCC 15 freestanding PGO checkpoint** (`vlens_pgo_checkpoint`) — works without rebuilding `libVitaLens.a`.
   - Unified **shader-miss recorder** (`vlens_shader_miss_record`) dumping `.cg` + `manifest.tsv` for offline baking.
2. **`VitaHardening.cmake` & `VitaLensPGO.cmake`:**
   - One-line `vitalens_harden_target(my_exe)` enforces `-mcpu=cortex-a9 -mfpu=neon`, injects the 8 KiB `VitaMetadataGap.ld` gap to prevent `vita-elf-create` 64 KiB boundary crashes, and runs a post-link **48 MiB `PT_LOAD` loader limit check**.
   - One-line `vitalens_enable_pgo(...)` turns on dual-stage GCC PGO (`-DVITALENS_PGO=GENERATE` -> `USE`) for any Vita target list.
3. **`vitalens.suprx` (Optional TaiHEN User Plugin):**
   - Drop onto **any retail Vita game, Unity port, `vitaGL` port, or static recomp** without recompiling.
   - Hooks `SceGxm` + `SceDisplay` to dump per-pass RT sizes, MSAA, color/depth formats, `FORCE_LOAD`/`FORCE_STORE`, draw/index counts, CPU submit us, `gxmFinish` us, VBlank us, and live `USER_RW`/`CDRAM`/`PHYCONT` free KiB.
   - Per-TitleID `ux0:data/VitaLens/<TITLEID>.ini` supports live TBDR diagnostic toggles (`disable_msaa`, `kill_force_load`, `fps_cap`).
4. **`tools/vitalens_host.py` (Zero-Dependency PC CLI):**
   - `analyze`: parses `vitalens.log` or `<TITLEID>_gxm.log`, prints bottleneck verdict, and resolves PCs via `arm-vita-eabi-addr2line`.
   - `elf-check`: validates 32-bit Vita ELF `PT_LOAD` sizes (<48 MiB) & segment-0 gap.
   - `pgo-finish`: merges freestanding GCC 15.2 `.gcov` snapshots and restores `OBJECT_SUMMARY`.
   - `pull`: fetches `vitalens.log` from Vita via `vita-agent`.

## Quick CMake Usage

```cmake
find_package(VitaLens REQUIRED)
target_link_libraries(my_app PRIVATE VitaLens::VitaLens)

vitalens_harden_target(my_app MAX_PT_LOAD_MIB 46)
vitalens_enable_pgo(
    EXE_TARGET my_app
    TARGETS my_runtime my_app
)
```
