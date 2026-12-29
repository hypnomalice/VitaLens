#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""VitaLens Host CLI — log/GXM/PC-sample analyzer, ELF 48 MiB PT_LOAD guard,
GCC freestanding PGO merger, and vita-agent pull helper."""

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

VITA_PT_LOAD_HARD_LIMIT = 48 * 1024 * 1024  # 48 MiB loader limit per segment
ARC_COUNTERS = 0x01A10000
OBJECT_SUMMARY = 0xA1000000


def parse_kv(line: str) -> dict:
    out = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def safe_int(val, default=0, base=10) -> int:
    try:
        return int(val, base) if isinstance(val, str) else int(val)
    except (TypeError, ValueError):
        return default


def safe_float(val, default=0.0) -> float:
    try:
        return float(val)
    except (TypeError, ValueError):
        return default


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
            kv = parse_kv(raw)
            if "avg_us" in kv or "fps" in kv:
                frames.append(kv)
        elif raw.startswith("VLENS_MEM "):
            kv = parse_kv(raw)
            if "min_user_kib" in kv:
                mems.append(kv)
        elif raw.startswith("VLENS_ZONE "):
            kv = parse_kv(raw)
            name = kv.get("name")
            if not name:
                continue
            z = zones[name]
            z["total_us"] += safe_int(kv.get("total_us"))
            z["max_us"] = max(z["max_us"], safe_int(kv.get("max_us")))
            z["calls"] += safe_int(kv.get("calls"))
            z["windows"] += 1
        elif raw.startswith("VLENS_PC "):
            kv = parse_kv(raw)
            pc_str = kv.get("pc")
            if not pc_str:
                continue
            try:
                pc = int(pc_str, 16)
            except ValueError:
                continue
            pcs[pc] += safe_int(kv.get("hits"))
            if "zone" in kv:
                pc_zones[pc] = kv["zone"]
        elif raw.startswith("VLENS_SUPRX_WIN "):
            suprx_wins.append(parse_kv(raw))
            suprx_passes = []
        elif raw.startswith("VLENS_SUPRX_PASS "):
            kv = parse_kv(raw)
            if "idx" in kv:
                suprx_passes.append(kv)
        elif raw.startswith(("VLENS_WARN ", "VLENS_WATCHDOG ")):
            warns.append(raw)
        elif raw.startswith("VLENS_SHADER_MISS "):
            shader_misses += 1

    print(f"=== VitaLens Analysis: {log_path} ===")
    if frames:
        avg_fps = sum(safe_float(f.get("fps")) for f in frames) / len(frames)
        avg_ft = sum(safe_int(f.get("avg_us")) for f in frames) / len(frames)
        peak_p95 = max(safe_int(f.get("p95_us")) for f in frames)
        peak_max = max(safe_int(f.get("max_us")) for f in frames)
        avg_cpu = sum(safe_int(f.get("cpu_us")) for f in frames) / len(frames)
        avg_gpu = sum(safe_int(f.get("gpu_wait_us")) for f in frames) / len(frames)
        avg_vb = sum(safe_int(f.get("vblank_us")) for f in frames) / len(frames)
        over33 = sum(safe_int(f.get("over33")) for f in frames)
        over50 = sum(safe_int(f.get("over50")) for f in frames)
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
        min_u = min(safe_int(m.get("min_user_kib")) for m in mems)
        min_c = min(safe_int(m.get("min_cdram_kib")) for m in mems)
        min_p = min(safe_int(m.get("min_phy_kib")) for m in mems)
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
            f"\nSUPRX GXM Snapshot ({last.get('title', 'UNKNOWN')}): FPS={last.get('fps', '0')} "
            f"avg={safe_int(last.get('avg_us'))/1000:.2f}ms scene_cpu={safe_int(last.get('scene_cpu_us'))/1000:.2f}ms "
            f"gxmFinish={safe_int(last.get('gxm_finish_us'))/1000:.2f}ms vblank={safe_int(last.get('vblank_us'))/1000:.2f}ms "
            f"passes={last.get('passes', '0')}"
        )
        fload_passes = [p for p in suprx_passes if "ld=1" in p.get("dep", "")]
        msaa_passes = [p for p in suprx_passes if safe_int(p.get("msaa")) > 0]
        if fload_passes:
            print(f"  [!] TBDR Flag: {len(fload_passes)} pass(es) have DEPTH FORCE_LOAD enabled")
        if msaa_passes:
            print(f"  [!] TBDR Flag: {len(msaa_passes)} pass(es) have hardware MSAA enabled")
        for p in suprx_passes:
            print(
                f"  P{safe_int(p.get('idx')):02d} RT={p.get('rt', '?')} msaa={p.get('msaa', '0')} "
                f"C={p.get('col', '?')} D={p.get('dep', '?')} "
                f"draws={p.get('draws', '0')} idx={p.get('indices', '0')} cpu={p.get('cpu_us', '0')}us"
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
    if e_phnum > 0 and (e_phentsize < 32 or e_phoff + e_phnum * e_phentsize > len(data)):
        print(f"Error: truncated or invalid ELF program header table in {elf}", file=sys.stderr)
        return 2

    warn_bytes = int(args.warn_mib * 1024 * 1024)
    rc = 0

    print(f"=== VitaLens ELF Viability Check: {elf.name} ===")
    loads = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if off + 32 > len(data):
            print(f"Error: program header #{i} out of bounds in {elf}", file=sys.stderr)
            return 2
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
    if len(blob) < 12 or blob[:4] != b"nfcg":
        raise ValueError(f"Invalid gcov stream header in {path}")
    gcov_version = blob[4:8]
    offset, largest = 0, 0
    names = set()
    while offset < len(blob):
        if offset + 12 > len(blob) or blob[offset:offset + 8] != b"nfcg" + gcov_version:
            raise ValueError(f"Invalid gcov filename record at {offset} in {path}")
        size, = struct.unpack_from("<I", blob, offset + 8)
        start = offset + 12
        end = start + size
        if size == 0 or end > len(blob) or blob[end - 1] != 0:
            raise ValueError(f"Truncated or unterminated filename record at {offset} in {path}")
        name = Path(blob[start:end - 1].decode("utf-8", errors="strict"))
        offset = end
        if name.parent != profile_dir or name.name in names:
            raise ValueError(f"Invalid or duplicate object in {path}: {name}")
        names.add(name.name)
        if offset + 16 > len(blob) or blob[offset:offset + 8] != b"adcg" + gcov_version:
            raise ValueError(f"Invalid gcov object record at {offset} in {path}")
        offset += 16
        while True:
            if offset + 4 > len(blob):
                raise ValueError(f"Truncated record tag at {offset} in {path}")
            tag, = struct.unpack_from("<I", blob, offset)
            offset += 4
            if not tag:
                break
            if offset + 4 > len(blob):
                raise ValueError(f"Truncated record length at {offset} in {path}")
            length, = struct.unpack_from("<i", blob, offset)
            offset += 4
            if length < 0 or length > len(blob) - offset:
                raise ValueError(f"Invalid or truncated record length ({length}) in {path}")
            if tag == ARC_COUNTERS and length > 0:
                if length % 8 != 0:
                    raise ValueError(f"Misaligned arc counter record ({length} bytes) in {path}")
                largest = max(
                    largest,
                    max(v for v, in struct.iter_unpack("<Q", blob[offset:offset + length])),
                )
            offset += length
    if not largest:
        raise ValueError(f"No executed arc counters in {path}")
    return names, largest, gcov_version


def cmd_pgo_finish(args) -> int:
    directory = Path(args.profile_dir).resolve()
    streams = [Path(s).resolve() for s in args.streams]
    if args.merge_tool:
        gcov_tool = shutil.which(args.merge_tool) or args.merge_tool
        for s in streams:
            subprocess.run([gcov_tool, "merge-stream", str(s)], check=True)

    measured = [read_gcov_stream(s, directory) for s in streams]
    gcov_version = measured[0][2]
    if any(ver != gcov_version for _, _, ver in measured):
        raise ValueError("Mismatched GCC gcov versions across input streams")

    names = {p.name for p in directory.glob("*.gcda")}
    if not names or any(names != run_names for run_names, _, _ in measured):
        raise ValueError(
            "Merged .gcda files differ from snapshots (run with --merge-tool arm-vita-eabi-gcov-tool first)"
        )

    summary = struct.pack("<IIII", OBJECT_SUMMARY, 8, len(streams), sum(v for _, v, _ in measured))
    for name in sorted(names):
        p = directory / name
        blob = p.read_bytes()
        if (
            len(blob) < 32
            or blob[:8] != b"adcg" + gcov_version
            or struct.unpack_from("<II", blob, 16) != (OBJECT_SUMMARY, 8)
        ):
            raise ValueError(f"Unexpected merged object summary in {name}")
        part = p.with_suffix(".partial")
        part.write_bytes(blob[:16] + summary + blob[32:])
        part.replace(p)

    report = {
        "objects": len(names),
        "runs": len(streams),
        "gcov_version": gcov_version.decode("ascii", errors="replace"),
        "run_max": {s.name: v for s, (_, v, _) in zip(streams, measured)},
        "sum_max": sum(v for _, v, _ in measured),
    }
    (directory / "vitalens-pgo-summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0


def cmd_pull(args) -> int:
    va = (
        args.agent
        or os.environ.get("VITA_AGENT_PY", "")
        or shutil.which("vita_agent.py")
        or shutil.which("vita-agent")
    )
    if not va:
        print(
            "Error: vita-agent not found. Pass --agent <path/to/vita_agent.py> "
            "or set the VITA_AGENT_PY environment variable.",
            file=sys.stderr,
        )
        return 2
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    remote = args.remote_dir.rstrip("/")
    target = f"{remote}/vitalens.log"
    dest = out / "vitalens.log"
    cmd = [sys.executable, va, "fs", "download", target, str(dest)] if va.endswith(".py") else [va, "fs", "download", target, str(dest)]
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

    p_pg = sub.add_parser("pgo-finish", help="Merge freestanding GCC .gcov snapshots into .gcda")
    p_pg.add_argument("profile_dir", help="Build profile directory containing .gcda outputs")
    p_pg.add_argument("streams", nargs="+", help="One or more Vita .gcov snapshot files")
    p_pg.add_argument("--merge-tool", default="", help="Optional gcov-tool path (e.g. arm-vita-eabi-gcov-tool)")
    p_pg.set_defaults(func=cmd_pgo_finish)

    p_pl = sub.add_parser("pull", help="Pull vitalens.log from PS Vita via vita-agent")
    p_pl.add_argument("remote_dir", help="Remote Vita dir (e.g. ux0:data/VitaLens/mygame)")
    p_pl.add_argument("out_dir", help="Local output dir")
    p_pl.add_argument("--agent", "--vita-agent", dest="agent", default="", help="Path to vita_agent.py or vita-agent")
    p_pl.set_defaults(func=cmd_pull)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
