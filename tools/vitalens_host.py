#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""VitaLens Host CLI — log/GXM/PC-sample analyzer, ELF 48 MiB PT_LOAD guard,
GCC 15.2 freestanding PGO merger, and vita-agent pull helper."""

import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

VITA_PT_LOAD_HARD_LIMIT = 48 * 1024 * 1024  # 48 MiB loader limit per segment
GCC_15_2 = b"*25B"
ARC_COUNTERS = 0x01A10000
OBJECT_SUMMARY = 0xA1000000


def parse_kv(line: str) -> dict:
    out = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def resolve_pcs(pcs, elf_path: Path, addr2line: str) -> dict:
    if not pcs or not elf_path or not elf_path.exists():
        return {}
    tool = shutil.which(addr2line) or addr2line
    try:
        inp = "\n".join(f"0x{pc:08x}" for pc in pcs) + "\n"
        proc = subprocess.run(
            [tool, "-f", "-C", "-e", str(elf_path)],
            input=inp,
            text=True,
            capture_output=True,
            check=True,
        )
        lines = proc.stdout.splitlines()
        resolved = {}
        for i, pc in enumerate(pcs):
            fn = lines[2 * i] if 2 * i < len(lines) else "??"
            loc = lines[2 * i + 1] if 2 * i + 1 < len(lines) else "??:0"
            resolved[pc] = f"{fn} ({loc})"
        return resolved
    except Exception as exc:
        print(f"[warn] addr2line failed ({exc})", file=sys.stderr)
        return {}


def cmd_analyze(args) -> int:
    log_path = Path(args.log)
    if not log_path.exists():
        print(f"Error: log not found: {log_path}", file=sys.stderr)
        return 2

    frames = []
    mems = []
    zones = defaultdict(lambda: {"total_us": 0, "max_us": 0, "calls": 0, "windows": 0})
    pcs = defaultdict(int)
    pc_zones = {}
    suprx_wins = []
    suprx_passes = []
    warns = []
    shader_misses = 0

    for raw in log_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if raw.startswith("VLENS_FRAME "):
            frames.append(parse_kv(raw))
        elif raw.startswith("VLENS_MEM "):
            mems.append(parse_kv(raw))
        elif raw.startswith("VLENS_ZONE "):
            kv = parse_kv(raw)
            z = zones[kv["name"]]
            z["total_us"] += int(kv.get("total_us", 0))
            z["max_us"] = max(z["max_us"], int(kv.get("max_us", 0)))
            z["calls"] += int(kv.get("calls", 0))
            z["windows"] += 1
        elif raw.startswith("VLENS_PC "):
            kv = parse_kv(raw)
            pc = int(kv["pc"], 16)
            pcs[pc] += int(kv.get("hits", 0))
            if "zone" in kv:
                pc_zones[pc] = kv["zone"]
        elif raw.startswith("VLENS_SUPRX_WIN "):
            suprx_wins.append(parse_kv(raw))
            suprx_passes = []
        elif raw.startswith("VLENS_SUPRX_PASS "):
            suprx_passes.append(parse_kv(raw))
        elif raw.startswith(("VLENS_WARN ", "VLENS_WATCHDOG ")):
            warns.append(raw)
        elif raw.startswith("VLENS_SHADER_MISS "):
            shader_misses += 1

    print(f"=== VitaLens Analysis: {log_path} ===")
    if frames:
        avg_fps = sum(float(f["fps"]) for f in frames) / len(frames)
        avg_ft = sum(int(f["avg_us"]) for f in frames) / len(frames)
        peak_p95 = max(int(f["p95_us"]) for f in frames)
        peak_max = max(int(f["max_us"]) for f in frames)
        avg_cpu = sum(int(f["cpu_us"]) for f in frames) / len(frames)
        avg_gpu = sum(int(f["gpu_wait_us"]) for f in frames) / len(frames)
        avg_vb = sum(int(f["vblank_us"]) for f in frames) / len(frames)
        over33 = sum(int(f["over33"]) for f in frames)
        over50 = sum(int(f["over50"]) for f in frames)
        print(
            f"Windows: {len(frames)} | Avg FPS: {avg_fps:.2f} | "
            f"Frame avg={avg_ft/1000:.2f}ms p95_peak={peak_p95/1000:.2f}ms max={peak_max/1000:.2f}ms "
            f"(>33ms: {over33}, >50ms: {over50})"
        )
        print(
            f"Phase Split: CPU={avg_cpu/1000:.2f}ms | GPU_wait={avg_gpu/1000:.2f}ms | "
            f"VBlank={avg_vb/1000:.2f}ms"
        )
        if avg_cpu > avg_gpu * 1.5 and avg_ft > 16700:
            print("-> Verdict: CPU-bound (prioritize GCC PGO, NEON hotpaths, or Core 1/2 offload)")
        elif avg_gpu > avg_cpu * 1.2 and avg_ft > 16700:
            print("-> Verdict: GPU/SGX543-bound (audit shaders with psp2shaderperf, MSAA/FORCE_LOAD, res scale)")

    if mems:
        min_u = min(int(m["min_user_kib"]) for m in mems)
        min_c = min(int(m["min_cdram_kib"]) for m in mems)
        min_p = min(int(m["min_phy_kib"]) for m in mems)
        print(
            f"Memory Min-Free Watermarks: USER_RW={min_u/1024:.1f} MiB | "
            f"CDRAM={min_c/1024:.1f} MiB | PHYCONT={min_p/1024:.1f} MiB"
        )

    if zones:
        print("\nTop CPU Zones (by cumulative time):")
        ranked = sorted(zones.items(), key=lambda kv: kv[1]["total_us"], reverse=True)
        for name, z in ranked[:15]:
            avg_call = z["total_us"] / max(z["calls"], 1)
            print(
                f"  {name:<24s} total={z['total_us']/1000:8.2f}ms "
                f"avg_call={avg_call:7.1f}us max={z['max_us']:7d}us calls={z['calls']}"
            )

    if pcs:
        total_hits = sum(pcs.values())
        top_pcs = sorted(pcs.items(), key=lambda kv: kv[1], reverse=True)[:20]
        syms = resolve_pcs([p for p, _ in top_pcs], Path(args.elf) if args.elf else None, args.addr2line)
        print(f"\nTop Sampled PCs (total={total_hits}):")
        for rank, (pc, hits) in enumerate(top_pcs, 1):
            label = pc_zones.get(pc) or syms.get(pc, "")
            print(f"  #{rank:02d} {100.0*hits/total_hits:5.1f}% ({hits:5d}) 0x{pc:08X} {label}")

    if suprx_wins:
        last = suprx_wins[-1]
        print(
            f"\nSUPRX GXM Snapshot ({last.get('title')}): FPS={last.get('fps')} "
            f"avg={int(last.get('avg_us',0))/1000:.2f}ms scene_cpu={int(last.get('scene_cpu_us',0))/1000:.2f}ms "
            f"gxmFinish={int(last.get('gxm_finish_us',0))/1000:.2f}ms vblank={int(last.get('vblank_us',0))/1000:.2f}ms "
            f"passes={last.get('passes')}"
        )
        fload_passes = [p for p in suprx_passes if "ld=1" in p.get("dep", "")]
        msaa_passes = [p for p in suprx_passes if int(p.get("msaa", 0)) > 0]
        if fload_passes:
            print(f"  [!] TBDR Flag: {len(fload_passes)} pass(es) have DEPTH FORCE_LOAD enabled")
        if msaa_passes:
            print(f"  [!] TBDR Flag: {len(msaa_passes)} pass(es) have hardware MSAA enabled")
        for p in suprx_passes:
            print(
                f"  P{int(p['idx']):02d} RT={p['rt']} msaa={p['msaa']} C={p['col']} D={p['dep']} "
                f"draws={p['draws']} idx={p['indices']} cpu={p['cpu_us']}us"
            )

    if shader_misses:
        print(f"\nShader Misses Captured: {shader_misses} (ready for offline psp2cgc / VitaBake)")
    if warns:
        print(f"\nWarnings / Watchdog Events ({len(warns)}):")
        for w in warns[:10]:
            print(f"  {w}")
    return 0


def cmd_elf_check(args) -> int:
    elf = Path(args.elf)
    if not elf.exists():
        print(f"Error: ELF not found: {elf}", file=sys.stderr)
        return 2
    data = elf.read_bytes()
    if len(data) < 52 or data[:4] != b"\x7fELF" or data[4] != 1:
        print(f"Error: not a 32-bit ELF: {elf}", file=sys.stderr)
        return 2

    e_phoff, = struct.unpack_from("<I", data, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 42)
    warn_bytes = int(args.warn_mib * 1024 * 1024)
    rc = 0

    print(f"=== VitaLens ELF Viability Check: {elf.name} ===")
    loads = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = struct.unpack_from(
            "<IIIIIIII", data, off
        )
        if p_type == 1:  # PT_LOAD
            loads.append((i, p_vaddr, p_filesz, p_memsz, p_flags))
            headroom_kib = (VITA_PT_LOAD_HARD_LIMIT - p_memsz) / 1024.0
            status = "OK"
            if p_memsz > VITA_PT_LOAD_HARD_LIMIT:
                status = "FAIL (>48 MiB Vita loader limit!)"
                rc = 1
            elif p_memsz > warn_bytes:
                status = f"WARN (>{args.warn_mib} MiB threshold)"
            print(
                f"  PT_LOAD#{i}: vaddr=0x{p_vaddr:08X} filesz={p_filesz/1048576:.2f}MiB "
                f"memsz={p_memsz/1048576:.2f}MiB headroom={headroom_kib:.1f}KiB [{status}]"
            )

    if len(loads) >= 2:
        seg0_end = loads[0][1] + loads[0][3]
        seg1_start = loads[1][1]
        gap = seg1_start - seg0_end
        dist_64k = 0x10000 - (seg0_end & 0xFFFF)
        print(
            f"  Segment 0->1 gap: {gap} bytes | seg0_end=0x{seg0_end:08X} "
            f"(distance to 64 KiB boundary: {dist_64k} bytes)"
        )
        if gap < 4096:
            print("  [!] WARN: Segment 0->1 gap < 4096 B; include VitaMetadataGap.ld to prevent vita-elf-create failure")
    return rc


def read_gcov_stream(path: Path, profile_dir: Path):
    blob = path.read_bytes()
    offset, largest = 0, 0
    names = set()
    while offset < len(blob):
        if blob[offset:offset + 8] != b"nfcg" + GCC_15_2:
            raise ValueError(f"Invalid GCC 15.2 filename record at {offset} in {path}")
        size, = struct.unpack_from("<I", blob, offset + 8)
        start = offset + 12
        offset = start + size
        name = Path(blob[start:offset - 1].decode())
        if not size or blob[offset - 1] != 0 or name.parent != profile_dir or name.name in names:
            raise ValueError(f"Invalid or duplicate object in {path}: {name}")
        names.add(name.name)
        if blob[offset:offset + 8] != b"adcg" + GCC_15_2:
            raise ValueError(f"Invalid GCC 15.2 object record at {offset} in {path}")
        offset += 16
        while True:
            tag, = struct.unpack_from("<I", blob, offset)
            offset += 4
            if not tag:
                break
            length, = struct.unpack_from("<i", blob, offset)
            offset += 4
            if length > len(blob) - offset:
                raise ValueError(f"Truncated record in {path}")
            if tag == ARC_COUNTERS and length > 0:
                largest = max(
                    largest,
                    max(v for v, in struct.iter_unpack("<Q", blob[offset:offset + length])),
                )
            offset += max(length, 0)
    if not largest:
        raise ValueError(f"No executed arc counters in {path}")
    return names, largest


def cmd_pgo_finish(args) -> int:
    directory = Path(args.profile_dir).resolve()
    streams = [Path(s).resolve() for s in args.streams]
    if args.merge_tool:
        gcov_tool = shutil.which(args.merge_tool) or args.merge_tool
        for s in streams:
            subprocess.run([gcov_tool, "merge-stream", str(s)], check=True)

    measured = [read_gcov_stream(s, directory) for s in streams]
    names = {p.name for p in directory.glob("*.gcda")}
    if not names or any(names != run_names for run_names, _ in measured):
        raise ValueError(
            "Merged .gcda files differ from snapshots (run with --merge-tool arm-vita-eabi-gcov-tool first)"
        )

    summary = struct.pack("<IIII", OBJECT_SUMMARY, 8, len(streams), sum(v for _, v in measured))
    for name in sorted(names):
        p = directory / name
        blob = p.read_bytes()
        if blob[:8] != b"adcg" + GCC_15_2 or struct.unpack_from("<II", blob, 16) != (OBJECT_SUMMARY, 8):
            raise ValueError(f"Unexpected merged object summary in {name}")
        part = p.with_suffix(".partial")
        part.write_bytes(blob[:16] + summary + blob[32:])
        part.replace(p)

    report = {
        "objects": len(names),
        "runs": len(streams),
        "run_max": {s.name: v for s, (_, v) in zip(streams, measured)},
        "sum_max": sum(v for _, v in measured),
    }
    (directory / "vitalens-pgo-summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0


def cmd_pull(args) -> int:
    va = args.vita_agent or os.environ.get(
        "VITA_AGENT_PY",
        "/home/sophie/.cache/nier-vita/vita-agent-use-main/client/vita_agent.py",
    )
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    remote = args.remote_dir.rstrip("/")
    target = f"{remote}/vitalens.log"
    dest = out / "vitalens.log"
    cmd = [sys.executable, va, "fs", "download", target, str(dest)]
    print("Running:", " ".join(cmd))
    return subprocess.run(cmd).returncode


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_an = sub.add_parser("analyze", help="Analyze VitaLens runtime or .suprx log")
    p_an.add_argument("log", help="Path to vitalens.log or <TITLEID>_gxm.log")
    p_an.add_argument("--elf", help="Optional unstripped ARMv7 ELF for PC symbol resolution")
    p_an.add_argument("--addr2line", default="arm-vita-eabi-addr2line", help="addr2line executable")
    p_an.set_defaults(func=cmd_analyze)

    p_el = sub.add_parser("elf-check", help="Check 48 MiB PT_LOAD limit & 64 KiB segment gap")
    p_el.add_argument("elf", help="Path to Vita .elf binary")
    p_el.add_argument("--warn-mib", type=float, default=46.0, help="Warn threshold in MiB")
    p_el.set_defaults(func=cmd_elf_check)

    p_pg = sub.add_parser("pgo-finish", help="Merge freestanding GCC 15.2 .gcov snapshots into .gcda")
    p_pg.add_argument("profile_dir", help="Build profile directory containing .gcda outputs")
    p_pg.add_argument("streams", nargs="+", help="One or more Vita .gcov snapshot files")
    p_pg.add_argument("--merge-tool", default="", help="Optional gcov-tool path (e.g. arm-vita-eabi-gcov-tool)")
    p_pg.set_defaults(func=cmd_pgo_finish)

    p_pl = sub.add_parser("pull", help="Pull vitalens.log from PS Vita via vita-agent")
    p_pl.add_argument("remote_dir", help="Remote Vita dir (e.g. ux0:data/VitaLens/billy)")
    p_pl.add_argument("out_dir", help="Local output dir")
    p_pl.add_argument("--vita-agent", default="", help="Path to vita_agent.py")
    p_pl.set_defaults(func=cmd_pull)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
