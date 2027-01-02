"""Independent OpenWSG Pure SoundGrid Server Admission Verifier (`wsg_sdk/admit.py`)."""
from __future__ import annotations

import ctypes as C, json, math, os, struct, subprocess as sp, sys, tempfile, time, zipfile
from contextlib import ExitStack
from pathlib import Path, PurePosixPath
from typing import Any

from . import PKG_DIR, POLICY_REV, PROVENANCE_12_FIELDS, SDK_ROOT, verifier_digest
from .build import _emit_profile_and_desc, verify_control_dlls, verify_linux_elf
from .model import (
    PLACEHOLDER_FOURCCS, WSG_FLOAT32, WSG_SG17_TAG1_FLOAT32, WsgAudioBuffer, bundle_control_model, bundle_digest,
    canonical_sha256, check_ledger_immutability, compatibility, extract_bundle_contract, load_registry, sha256_file,
    validate_compute, _ACCELD, _HEX40, _HEX64, _read_json,
)
from .pack import FORBIDDEN_SOURCE_SUFFIXES
from .resources import require

RT_HOOK_NAMES = tuple("""malloc calloc realloc free pthread_mutex_lock pthread_rwlock_rdlock pthread_rwlock_wrlock
    pthread_cond_wait pthread_cond_timedwait sem_wait sched_yield open openat fopen read write poll epoll_wait
    socket connect mmap munmap sleep usleep nanosleep aligned_alloc posix_memalign memalign valloc pvalloc
    clock_nanosleep pthread_spin_lock pthread_mutex_timedlock sem_timedwait pselect ppoll __cxa_throw""".split())
RT_PHASE_NAMES = ("first_callback", "steady", "state_switch", "queue_saturation", "active")
CYCLE_LIMITS = {"p99": 36_000, "max_48000": 225_000, "max_96000": 135_000}
AUDIT_BLOCKS = (1, 4, 8, 32, 64)
BENCH_SIZES = (1, 7, 8, 31, 32, 64, 193)
BASE_KHZ = 3_000_000
_CANARY = b"\xa5" * 32
_PTR, _I64 = C.c_void_p, C.c_int64
_PROCESS = [_PTR, _I64, _I64, _PTR, _I64, _PTR, _PTR, _PTR, _PTR, _PTR]


def _peak_limit(limits: dict[str, int], fs: int) -> tuple[str, int]:
    if f"max_{fs}" in limits:
        return f"max_{fs}", limits[f"max_{fs}"]
    if fs <= 48000:
        return "max_48000", limits["max_48000"]
    if fs <= 96000:
        return "max_96000", limits["max_96000"]
    return f"max_{fs}", max(1, (limits["max_96000"] * 96000) // fs)


def _stats(samples, khz):
    """Nearest-rank percentiles, rounded up only after normalization."""
    raw = sorted(samples)
    norm = lambda value: (value * BASE_KHZ + khz - 1) // khz
    return {"n": len(raw), "raw_max": raw[-1], "max": norm(raw[-1]),
            **{f"p{q}": norm(raw[math.ceil(len(raw) * q / 100) - 1]) for q in (50, 90, 95, 99, 99.9)}}


def _timings(samples, khz):
    cpu, ticks = zip(*samples)
    i = cpu.index(max(cpu))
    return {"cpu_cycles_3ghz": _stats(cpu, BASE_KHZ), "wall_cycles_3ghz": _stats(ticks, khz),
            "cpu_peak_block": i, "wall_at_cpu_peak_3ghz": (ticks[i] * BASE_KHZ + khz - 1) // khz}


class _Replay(ExitStack):
    """Own all memory passed to a single Linux route, including Coefs and `<ExternalReq>` buffers."""
    def __init__(self, lib, rt, fmt, pre):
        super().__init__()
        self.rt, self.pre = rt, pre
        self.alloc, self.dealloc = (getattr(lib, rt["entry"] + suffix, None) for suffix in ("_Alloc", "_Dealloc"))
        for fn in (self.alloc, self.dealloc):
            if fn is not None:
                fn.argtypes, fn.restype = [_PTR] * 3, None
        self.fn = getattr(lib, rt["entry"])
        self.fn.argtypes, self.fn.restype = _PROCESS, None
        self.fs = rt.get("sample_rate", 48000)
        self.coef = {k: C.create_string_buffer(bytes.fromhex(v)) for k, v in rt["packets"].items()}
        self.states, self.pos = {}, 0
        self.delta, self.cpu = C.c_uint32(), C.c_uint64()
        self.error_id = f"{rt['component']} {self.fs} Hz fmt={fmt}"
        self.ext_bufs, self.ext_spans = [], []
        for req in rt.get("external") or ():
            pay = max(64, 4 * int(req.get("size", 0)))
            buf = C.create_string_buffer(pay + 64)
            C.memset(buf, 0, pay)
            C.memmove(C.byref(buf, pay), _CANARY, 32)
            self.ext_bufs.append(buf)
            self.ext_spans.append((buf, pay))
        self.ext_table = (_PTR * len(self.ext_bufs))(*(C.addressof(b) for b in self.ext_bufs)) if self.ext_bufs else None
        self.ext_ptr = C.cast(self.ext_table, _PTR) if self.ext_table is not None else None
        def bus(count):
            lanes = [(C.c_float * max(BENCH_SIZES))() for _ in range(count)]
            desc = (WsgAudioBuffer * count)(*(WsgAudioBuffer(C.addressof(x), 1, fmt) for x in lanes))
            return lanes, desc
        self.inputs, self.src = bus(rt["num_inputs"])
        self.outputs, self.dst = bus(rt["num_outputs"])

    def _check_ext_canaries(self):
        for idx, (buf, pay) in enumerate(self.ext_spans):
            if buf.raw[pay:pay + 32] != _CANARY:
                raise RuntimeError(f"{self.error_id}: ExternalReq[{idx}] buffer overflow")

    def call(self, label, n=8, *, state="main", phase=1, signal="tone", poison=math.nan):
        if state not in self.states:
            self.states[state] = _b = C.create_string_buffer(max(64, 4 * self.rt["states"])); C.memset(_b, 0, len(_b))
            args = (self.coef[label], self.states[state], self.ext_ptr)
            if self.alloc is not None: self.alloc(*args)
            if self.dealloc is not None: self.callback(self.dealloc, *args)
            self._check_ext_canaries()
        for c, lane in enumerate(self.inputs):
            if signal == "tone":
                omega = 2 * math.pi * (997, 1613, 431, 2111)[c % 4] / self.fs
                amp = .25 * (1, -.85, .6, -.5)[c % 4]
                lane[:n] = [amp * math.cos(omega * (self.pos + i)) for i in range(n)]
            else:
                (C.c_uint32 * n).from_buffer(lane)[:] = [0x1BE0 if signal == "sub" else 0x3E000000] * n
        self.pos += n
        for lane in self.outputs:
            lane[:n] = [poison] * n
        args = (self.src, len(self.src), n, self.dst, len(self.dst), None, self.coef[label], self.states[state], self.ext_ptr, None)
        if self.pre is None:
            self.fn(*args)
            cycles = 0
        else:
            self.pre.sf_rt_set_phase(phase)
            delta = C.byref(self.delta) if signal != "tone" or label == "invalid" else None
            ticks = self.pre.sf_rt_call_process_timed(self.fn, *args, delta, C.byref(self.cpu))
            if not ticks:
                raise RuntimeError("Invalid thread CPU or TSC timing")
            cycles = self.cpu.value, ticks
            if delta and self.delta.value:
                raise RuntimeError(f"{self.error_id}: MXCSR not restored ({self.delta.value:#x}) on {signal}")
        self._check_ext_canaries()
        for lane in self.outputs:
            values = lane[:n]
            if label == "invalid" and any(x & 0x7fffffff for x in (C.c_uint32 * n).from_buffer(lane)):
                raise RuntimeError(f"{self.error_id}: fail-silent violation at 0 Hz (poison={poison})")
            if not all(map(math.isfinite, values)):
                raise RuntimeError(f"{self.error_id}: non-finite output on {label}")
        return cycles

    def mute_peak(self, n):
        return max((abs(x) for lane in self.outputs for x in lane[:n]), default=0.)

    def eagain(self):
        peak = 0.
        for _ in range(8):
            for label in ("default", "bypass", "mute"):
                self.call(label, n=64, state=label)
            peak = max(peak, self.mute_peak(64))
        if peak > 1e-7:
            raise RuntimeError(f"Mute not silent on {self.error_id}: {peak}")
        return {"mute_max_abs": peak}

    def bench(self, khz):
        fixed = [self.call("default", phase=1 if i else 0) for i in range(256)]
        variable = {n: [] for n in BENCH_SIZES}
        for _ in range(128):
            for n in BENCH_SIZES:
                variable[n].append(self.call("default", n=n, state="variable"))
        return {"fixed_8": _timings(fixed, khz), "variable": {n: _timings(v, khz) for n, v in variable.items()},
                "variable_all": _timings((x for samples in variable.values() for x in samples), khz)}

    def subnormal_comparison(self):
        """Median paired slowdown: ABBA/BAAB cancels first-call bias and local clock drift."""
        normal, sub, ratios = [], [], []
        for i in range(257):
            order = ("normal", "sub") if i % 2 == 0 else ("sub", "normal")
            for signal in (*order, *reversed(order)):
                _, ticks = self.call("default", state=signal, signal=signal)
                (sub if signal == "sub" else normal).append(ticks)
            ratios.append((sub[-2] + sub[-1]) / (normal[-2] + normal[-1]))
        return {"normal_p50_raw": sorted(normal)[256], "subnormal_p50_raw": sorted(sub)[256],
                "paired_trials": len(ratios), "subnormal_ratio": sorted(ratios)[len(ratios) // 2], "mxcsr_restored": True}

    def audit(self, khz, limits, errors):
        deadline, peak = time.perf_counter_ns(), 0.
        tempo = []
        for i in range(120):
            if i == 0: phase, key = 0, "default"
            elif 72 <= i < 96: phase, key = 2, ("default", "tuned", "bypass", "mute")[(i - 72) // 6]
            else: phase, key = (1 if i < 72 else 3), "tuned"
            tempo.append(self.call(key, phase=phase))
            if key == "mute": peak = max(peak, self.mute_peak(8))
            deadline += round(8e9 / self.fs)
            rem = deadline - time.perf_counter_ns()
            if rem > 50_000: time.sleep(rem / 1e9)
        samples = {"tempo": tempo}
        for key, count in (("default", 256), ("stress", 128), ("active", 384)):
            samples[key] = [self.call(key, state=key, phase=4 if key == "active" else 1) for _ in range(count)]
        stats = {key: _timings(v, khz) for key, v in samples.items()}
        lim_key, limit = _peak_limit(limits, self.fs)
        overruns = sum(cycles > limit for seq in samples.values() for cycles, _ in seq)
        cpu = {key: row["cpu_cycles_3ghz"] for key, row in stats.items()}
        worst = max(cpu, key=lambda k: cpu[k]["max"])
        maximum = cpu[worst]["max"]
        if "p99" in limits and cpu["default"]["p99"] > limits["p99"]:
            errors.append(f"{self.error_id}: p99 {cpu['default']['p99']} > {limits['p99']} CPU cycles (default)")
        if maximum > limit:
            errors.append(f"{self.error_id}: {lim_key} {maximum} > {limit} CPU cycles ({worst})")
        # Exercise variable block sizes (1, 4, 8, 32, 64) for RT hooks, MXCSR, mute, fail-silent, and scaled deadline.
        var_blocks = {}
        for blk in AUDIT_BLOCKS:
            var_seq = [self.call("default", n=blk, state="var", phase=1, signal="sub" if j == 0 else "tone") for j in range(16)]
            self.call("mute", n=blk, state="var_mute", phase=1)
            peak = max(peak, self.mute_peak(blk))
            for poison in (math.nan, 12345.):
                self.call("invalid", n=blk, state="invalid", poison=poison)
            var_blocks[str(blk)] = v_stat = _timings(var_seq, khz)
            scaled_lim = limit * max(8, blk) // 8
            if v_stat["cpu_cycles_3ghz"]["max"] > scaled_lim:
                errors.append(f"{self.error_id}: variable n={blk} {v_stat['cpu_cycles_3ghz']['max']} > {scaled_lim} CPU cycles")
        if peak > 1e-7:
            errors.append(f"{self.error_id}: mute peak {peak} > 1e-7")
        paired = self.subnormal_comparison()
        if paired["subnormal_ratio"] >= 1.25:
            errors.append(f"{self.error_id}: subnormal inflation {paired['subnormal_ratio']:.4f} >= 1.25")
        return {"blocks": len(tempo), "peak_overruns": overruns, "cycles": stats, "variable_blocks": var_blocks,
                "max_cpu_cycles": maximum, "max_cpu_us": maximum / 3000, "mute_max_abs": peak, "fail_silent": True, **paired}


def run_linux_rt_worker(cfg_path: Path) -> dict[str, Any]:
    """Run inside the isolated LD_PRELOAD process. Never time the ctypes call itself."""
    cfg = _read_json(cfg_path)
    pre, mode = C.CDLL(cfg["preload_path"]), cfg["mode"]
    routes, errors = [], []
    if mode == "eagain":
        pre.sf_set_block_pthread.argtypes, pre.sf_set_block_pthread.restype = [C.c_int], None
        pre.sf_get_blocked_pthread_calls.restype = C.c_uint64
        pre.sf_set_block_pthread(1)
    else:
        pre.sf_rt_reset.restype = pre.sf_rt_set_phase.restype = pre.sf_rt_get_phase_counts.restype = None
        pre.sf_rt_get_phase_counts.argtypes = [C.c_int, C.POINTER(C.c_uint64), C.c_size_t]
        pre.sf_rt_call_process_timed.argtypes = [_PTR, *_PROCESS, C.POINTER(C.c_uint32), C.POINTER(C.c_uint64)]
        pre.sf_rt_tsc_khz.restype = pre.sf_rt_call_process_timed.restype = C.c_uint64
        pre.sf_rt_reset()
        khz = pre.sf_rt_tsc_khz()
        if not khz: raise RuntimeError("TSC calibration failed")
    def phase_counts():
        phases, arr = {}, (C.c_uint64 * len(RT_HOOK_NAMES))()
        for i, phase in enumerate(RT_PHASE_NAMES):
            pre.sf_rt_get_phase_counts(i, arr, len(arr))
            phases[phase] = dict(zip(RT_HOOK_NAMES, arr))
        return phases
    lib, limits = C.CDLL(cfg["elf_path"], mode=getattr(os, "RTLD_NOW", 2)), cfg.get("limits", CYCLE_LIMITS)
    for rt in cfg["routes"]:
        for fmt in ((WSG_FLOAT32,) if mode == "eagain" else (WSG_SG17_TAG1_FLOAT32, WSG_FLOAT32)):
            row = dict(component=rt["component"], entry=rt["entry"], format=fmt, sample_rate=rt.get("sample_rate", 48000))
            try:
                with _Replay(lib, rt, fmt, None if mode == "eagain" else pre) as replay:
                    if mode == "eagain": row.update(replay.eagain())
                    elif mode == "bench": row.update(replay.bench(khz))
                    else:
                        before, failures = phase_counts(), []
                        first = replay.audit(khz, limits, failures)
                        row.update(first)
                if mode == "rt_audit":
                    if (cfg.get("peak_recheck", True) and not cfg.get("physical_sgs") and first["peak_overruns"] == 1
                            and len(failures) == 1 and phase_counts() == before):
                        row["peak_recheck"] = [dict(first, errors=failures)]
                        failures = []
                        with _Replay(lib, rt, fmt, pre) as retry:
                            second = retry.audit(khz, limits, failures)
                        row["peak_recheck"].append(dict(second, errors=failures))
                        row.update(second)
                    errors.extend(failures)
            except RuntimeError as exc:
                errors.append(str(exc))
            routes.append(row)
    report = dict(mode=mode, routes=routes, errors=errors)
    if mode == "eagain":
        return dict(report, blocked_pthread_calls=pre.sf_get_blocked_pthread_calls())
    phases = phase_counts()
    totals = {h: sum(row[h] for row in phases.values()) for h in RT_HOOK_NAMES}
    return dict(report, phases=phases, totals=totals, host_tsc_khz=khz, normalized_khz=BASE_KHZ)


def _routes(runtime, base):
    for r in runtime["routes"]:
        if r["os"] == "Linux" and r["kind"] == "nsPI":
            require(type(base) is int and 8000 <= base <= r["max_sample_rate"], "Invalid replay rate range")
            rates = sorted({base, r["max_sample_rate"]} | {v for v in (48000, 96000) if base <= v <= r["max_sample_rate"]})
            for fs in rates:
                yield dict(r, sample_rate=fs)


def _check_block_packet(raw: bytes, fs: int, label: str, runtime: dict[str, Any]) -> None:
    params = runtime.get("parameters") or ()
    n_params = len(params)
    cap = max(n_params, 16)
    require(len(raw) == (cap + 4) * 4, f"SfParams byte length mismatch for {fs} Hz ({len(raw)} != {(cap + 4) * 4})")
    rate, count, mute, bypass, *vals = struct.unpack(f"<4I{cap}f", raw)
    require(rate == fs and (not n_params or count == n_params) and mute in (0, 1) and bypass in (0, 1),
            f"SfParams header mismatch for {fs} Hz ({label})")
    if fs:
        require(mute == int(label == "mute") and bypass == int(label == "bypass"),
                f"SfParams mute/bypass flag mismatch on {label}")
        for idx, p in enumerate(params):
            v = vals[idx]
            require(math.isfinite(v) and p["min"] - 1e-4 <= v <= p["max"] + 1e-4,
                    f"SfParams[{p['name']}]={v} out of ParamXML domain [{p['min']}, {p['max']}]")


def _payloads(runtime, fx_dir):
    doc = _read_json(fx_dir / "fixtures_manifest.json")
    digest = doc.pop("fixtures_sha256")
    require(digest == canonical_sha256(doc), "Fixture manifest digest mismatch")
    base, packets, route_packets = doc["sample_rate"], doc["replay_packets"], doc.get("route_packets") or {}
    contract = _read_json(fx_dir.parent / "contract/contract.json")
    require(base == contract["min_sample_rate"], "Replay minimum rate differs from processor contract")
    if contract["mode"] == "block":
        for fs, cases in packets.items():
            for label, pkt in cases.items():
                _check_block_packet(bytes.fromhex(pkt), int(fs), label, runtime)
    payloads = []
    for r in _routes(runtime, base):
        fs, rkey = r["sample_rate"], f"{r['component']}_{r['kind']}"
        r_pkts = route_packets.get(rkey, packets)
        invalid = r_pkts["0"]["default"]
        for label, pkt in r_pkts[str(base)].items():
            if (fx_dir / f"{rkey}_{label}.bin").read_bytes().hex() != pkt:
                raise ValueError(f"Fixture/replay mismatch: {rkey}_{label}")
        require(str(fs) in r_pkts, f"Missing replay packets for {fs} Hz")
        row = dict(r_pkts[str(fs)], invalid=invalid)
        if not {"default", "tuned", "stress", "active", "bypass", "mute"} <= row.keys() or invalid in r_pkts[str(fs)].values():
            raise ValueError(f"Missing or indistinguishable test packets: {fs} Hz")
        require(all(len(bytes.fromhex(p)) == 4 * r["coefs"] for p in row.values()), f"Bad Coefs size for {rkey} at {fs} Hz")
        payloads.append(dict(r, packets=row))
    require(payloads, "No Linux nsPI route to replay")
    return payloads


def _images(bundle):
    folder = bundle / "Contents/Linux64"
    return [folder / "XLMC"] + ([folder / "XLAV"] if (folder / "XLAV").is_file() else [])


def _run_control_probe(stage: Path, bundle_dir: Path, runtime: dict[str, Any], proc_doc: dict[str, Any]) -> dict[str, Any]:
    """Verify openwsg_sync.json, PE schema parity, offline allocator resilience, XPst strict schema, and GraphicStream."""
    sync_path = bundle_dir / "Contents/Resources/openwsg_sync.json"
    require(sync_path.is_file(), "Missing Contents/Resources/openwsg_sync.json")
    sync = _read_json(sync_path)
    n_params = runtime["param_count"]
    require(isinstance(sync, dict) and sync.get("schema") == 1 and sync.get("plugin_id") == runtime["plugin_id"],
            "Invalid openwsg_sync.json header")
    mon, trig = sync.get("local_monitor_params"), sync.get("trigger_params")
    for grp in (mon, trig):
        require(isinstance(grp, list) and grp == sorted(set(grp)) and all(type(i) is int and 0 <= i < n_params for i in grp),
                "Invalid openwsg_sync.json parameter index list")
    require(set(mon).isdisjoint(trig), "openwsg_sync.json parameter groups must be disjoint")

    if not sys.platform.startswith("linux"):
        return dict(status="skipped_non_linux", sync_verified=True)
    probe_dir, shim_dir = stage / "ctrl_probe", stage / "ctrl_shim"
    probe_dir.mkdir(exist_ok=True); shim_dir.mkdir(exist_ok=True)
    for hdr in ("windows.h", "shlwapi.h", "xmllite.h"):
        (shim_dir / hdr).write_text('#include "control_win32_shim.hpp"\n', encoding="ascii", newline="\n")
    m = bundle_control_model(bundle_dir, proc_doc)
    profile_inc, plugin_desc, _, _ = _emit_profile_and_desc(m)
    for name, text in (("profile", profile_inc), ("plugin_desc", plugin_desc),
                       ("registry", m["registry_inc"]), ("tier2_assets", m["tier2_inc"])):
        (probe_dir / f"{name}.inc").write_text(text, encoding="ascii", newline="\n")
    if m["tier2_assets"]:
        (probe_dir / "sfwp_tier2_assets.inc").write_text(m["sfwp_tier2_inc"], encoding="ascii", newline="\n")
    defs = ["-DSFWP_BLOCK_EFFECT", "-DSFWP_PROXY", "-DSFWP_RELEASE", f"-DSFWP_VIEW_CAPACITY={m['visible_capacity']}"]
    if m["capacity"] != 16: defs.append(f"-DSFWP_PROJECT_CAPACITY={m['capacity']}")
    if m["xlav"]: defs.append("-DSFWP_HAS_XLAV")
    exe = probe_dir / "control_admit"
    comp = sp.run([os.environ.get("WSG_LINUX_CXX", "g++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                   "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", *defs,
                   f"-I{probe_dir}", f"-I{shim_dir}", f"-I{PKG_DIR / 'probes'}",
                   f"-I{SDK_ROOT / 'include'}", f"-I{SDK_ROOT / 'runtime/control'}",
                   str(PKG_DIR / "probes/control_admit.cpp"), "-pthread", "-o", str(exe)], capture_output=True, text=True)
    require(comp.returncode == 0, f"Control probe compile failed: {comp.stderr.strip()[-400:]}")
    ctrl_dll = bundle_dir / "Contents/Win64" / f"{runtime['name']}.dll"
    res = sp.run([str(exe), str(ctrl_dll)], capture_output=True, text=True, timeout=30)
    require(res.returncode == 0, f"Control admission probe failed: {(res.stderr or res.stdout).strip()}")
    return dict(status="passed", sync_verified=True, xpst_strict_schema=True, offline_allocator=True, graphic_stream=True)


def _compile_and_run_linux_replay(stage, bundle_dir, runtime, fx_dir, *, cycle_limits=None, bench=False, physical_sgs=False, peak_recheck=True):
    if not sys.platform.startswith("linux"):
        return dict(status="blocked", summary="Linux host required for ELF replay", evidence={})
    results, errors = {}, []
    limits = {**CYCLE_LIMITS, **(cycle_limits or {})}
    if limits.keys() != CYCLE_LIMITS.keys() or any(type(v) is not int or v < 0 for v in limits.values()):
        raise ValueError(f"Invalid cycle limits: {limits}")
    evidence = dict(images=results, errors=errors, normalized_khz=BASE_KHZ)
    if not bench:
        evidence.update(cycle_limits=limits, gate_clock="cpu_cycles_3ghz", physical_sgs=physical_sgs, peak_recheck=peak_recheck and not physical_sgs)
    try:
        routes = _payloads(runtime, fx_dir)
        for mode in (("bench",) if bench else ("rt_audit", "eagain")):
            probe = "eagain" if mode == "eagain" else "rt"
            so = stage / f"{probe}_preload.so"
            sp.run([os.environ.get("WSG_LINUX_CC", "gcc"), "-std=c11", "-O2", "-shared", "-fPIC",
                    PKG_DIR / f"probes/{probe}_preload.c", "-ldl", "-lpthread", "-o", so], check=True)
            for img in _images(bundle_dir):
                if bench: verify_linux_elf(img)
                key = f"{img.name}_{mode}"
                wcfg = stage / f"{key}.json"
                wcfg.write_text(json.dumps(dict(mode=mode, elf_path=str(img), preload_path=str(so), routes=routes,
                                                limits=limits, physical_sgs=physical_sgs, peak_recheck=peak_recheck)))
                env = {**os.environ, "LD_PRELOAD": str(so), "PYTHONPATH": str(PKG_DIR.parent)}
                res = sp.run([sys.executable, "-O", "-B", "-m", "wsg_sdk", "_rt-worker", wcfg], env=env,
                             capture_output=True, text=True, timeout=180)
                if res.returncode:
                    errors.append(f"{key} failed (rc={res.returncode}): {res.stderr.strip()[-600:]}")
                    continue
                data = results[key] = json.loads(res.stdout)
                data["elf_sha256"] = sha256_file(img)
                errors.extend(f"{key}: {msg}" for msg in data["errors"])
                if bad := {k: v for k, v in data.get("totals", {}).items() if v}:
                    errors.append(f"{key} RT hook violations: {bad}")
    except (OSError, LookupError, ValueError, TypeError, AttributeError, sp.SubprocessError) as exc:
        errors.append(f"Replay failed: {exc}")
    summary = "3.0 GHz fixed-8 and variable-block benchmark" if bench else "37-hook fmt=1/4 multi-rate variable-block, cycles, fail-silent, MXCSR and EAGAIN passed"
    return dict(status="failed" if errors else "passed", summary="; ".join(errors) or summary, evidence=evidence)


def _topology_limits(topology=None):
    return {**CYCLE_LIMITS, "p99": 150_000} if topology == "cross_instance_coeff" else CYCLE_LIMITS


def _release_limits(limits, topology=None):
    base = _topology_limits(topology)
    return limits.keys() == base.keys() and all(type(n) is int and 0 <= n <= base[k] for k, n in limits.items())


def validate_rt_evidence(report):
    """Reconcile both workers with independent ELF and Linux nsPI evidence, including persisted reports."""
    try:
        checks = {c["id"]: c for c in report["checks"]}
        static, replay = checks["elf_and_pe_static_gate"], checks["linux_rt_preload_and_tempo_replay"]
        for gate in (static, replay):
            require(gate["status"] == "passed" and gate["evidence"]["errors"] == [], f"Invalid {gate['id']}")
        ev, binary = replay["evidence"], static["evidence"]
        topo = checks.get("contract_and_fixture_binding", {}).get("evidence", {}).get("compute_topology")
        images, limits, elfs = ev["images"], ev["cycle_limits"], binary["elfs"]
        require(_release_limits(limits, topo) and ev["normalized_khz"] == BASE_KHZ and ev["gate_clock"] == "cpu_cycles_3ghz", "Invalid RT cycle limits or clock")
        modes = {"rt_audit": (WSG_SG17_TAG1_FLOAT32, WSG_FLOAT32), "eagain": (WSG_FLOAT32,)}
        require("XLMC" in elfs and set(images) == {f"{e}_{m}" for e in elfs for m in modes}, "RT image coverage mismatch")
        zeros = dict.fromkeys(RT_HOOK_NAMES, 0)
        for key, worker in images.items():
            elf, mode = key.split("_", 1)
            require(worker["mode"] == mode and worker["errors"] == [] and worker["elf_sha256"] == elfs[elf]["sha256"], f"Invalid worker: {key}")
            expected = sorted((*r, fmt) for r in binary["nsPI"] for fmt in modes[mode])
            actual = sorted((r["component"], r["entry"], r["sample_rate"], r["format"]) for r in worker["routes"])
            require(expected and expected == actual, f"RT route coverage mismatch: {key}")
            if mode == "eagain":
                require(worker["blocked_pthread_calls"] >= 0 and all(r["mute_max_abs"] <= 1e-7 for r in worker["routes"]), f"Invalid EAGAIN evidence: {key}")
                continue
            require(worker["totals"] == zeros and worker["phases"] == dict.fromkeys(RT_PHASE_NAMES, zeros)
                    and worker["normalized_khz"] == BASE_KHZ, f"Invalid hook evidence: {key}")
            for row in worker["routes"]:
                cpu = {k: row["cycles"][k]["cpu_cycles_3ghz"] for k in ("tempo", "default", "stress", "active")}
                peak = max(v["max"] for v in cpu.values())
                _, r_lim = _peak_limit(limits, int(row["sample_rate"]))
                vblks = row.get("variable_blocks") or {}
                require(set(map(int, vblks)) == set(AUDIT_BLOCKS), f"Missing variable block evidence: {key}")
                require(row["fail_silent"] and row["mxcsr_restored"] and row["subnormal_ratio"] < 1.25 and row["mute_max_abs"] <= 1e-7, f"Invalid RT checks: {key}")
                require(cpu["active"]["n"] >= 384 and cpu["default"]["p99"] <= limits["p99"] and peak == row["max_cpu_cycles"] <= r_lim, f"Invalid RT timings: {key}")
    except (LookupError, TypeError, AttributeError) as exc:
        raise ValueError(f"Malformed RT evidence: {exc}") from exc


def _extract(candidate_zip, extract_dir):
    iso_errs: list[str] = []
    try:
        with zipfile.ZipFile(candidate_zip, "r") as zf:
            for info in zf.infolist():
                norm = info.filename.replace("\\", "/")
                px = PurePosixPath(norm)
                if norm.startswith("/") or ".." in px.parts: iso_errs.append(f"Unsafe ZIP path: {norm}"); continue
                if "project" in px.parts: iso_errs.append(f"Forbidden project/ tree in ZIP: {norm}")
                if px.suffix.lower() in FORBIDDEN_SOURCE_SUFFIXES: iso_errs.append(f"Forbidden source file in ZIP: {norm}")
                if px.name == "AVXProcessor.dll": iso_errs.append(f"Abolished Windows AVXProcessor.dll present in ZIP: {norm}")
                if not info.is_dir():
                    dst = extract_dir / Path(*px.parts)
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(zf.read(info))
    except Exception as exc:
        iso_errs.append(f"ZIP extraction failed: {exc}")
    return iso_errs


def bench(candidate: Path) -> dict[str, Any]:
    """Profile a build tree or ZIP using its sealed sibling fixtures."""
    with tempfile.TemporaryDirectory(prefix="wsg-bench-") as td:
        stage = Path(td)
        try:
            bundle = Path(candidate).resolve(strict=True)
            root = bundle.parent.parent if bundle.parent.name == "build" else bundle.parent
            if bundle.is_file():
                root = stage / "pkg"
                if errors := _extract(bundle, root):
                    raise ValueError("; ".join(errors))
                bundle, = (p for p in root.glob("*.bundle") if p.is_dir())
            fx = root / "fixtures"
            if _read_json(fx / "fixtures_manifest.json")["bundle_sha256"] != bundle_digest(bundle):
                raise ValueError("Fixtures are for a different bundle")
            return _compile_and_run_linux_replay(stage, bundle, extract_bundle_contract(bundle), fx, bench=True)
        except Exception as exc:
            return dict(status="failed", summary=str(exc), evidence={})


def verify_candidate(
    candidate_zip: Path, *, provenance_path: Path | None = None, registry_path: Path | None = None,
    ledger_path: Path | None = None, require_ledger: bool = False, run_rt_replay: bool = True, physical_sgs: bool = False, peak_recheck: bool = True,
    cycle_limits: dict[str, int] | None = None, strict_glibc: tuple[int, ...] | None = None,
) -> dict[str, Any]:
    """Run all 6 non-short-circuiting OpenWSG Pure Server admission checks on `candidate_zip`."""
    candidate_zip = Path(candidate_zip).resolve(strict=True)
    zip_sha, v_sha, checks = sha256_file(candidate_zip), verifier_digest(), []
    def metadata(path, errors):
        try:
            doc = _read_json(path) if path and path.is_file() else {}
            require(isinstance(doc, dict), "expected a JSON object")
            return doc
        except (OSError, ValueError, RecursionError) as exc:
            errors.append(f"{path.name}: {exc}")
            return {}
    def gate(name, errors, success, **data):
        checks.append(dict(id=name, required=True, status="failed" if errors else "passed",
                           summary="; ".join(errors) or success, evidence=dict(errors=errors, **data)))
    with tempfile.TemporaryDirectory(prefix="wsg-admit-") as td:
        stage, extract_dir = Path(td), Path(td) / "pkg"
        extract_dir.mkdir()
        iso_errs = _extract(candidate_zip, extract_dir)
        bundles = sorted(p for p in extract_dir.iterdir() if p.is_dir() and p.name.endswith(".bundle"))
        bundle_dir = bundles[0] if len(bundles) == 1 else None
        runtime, actual_bundle_sha = {}, ""
        if bundle_dir is not None:
            try:
                runtime = extract_bundle_contract(bundle_dir)
                actual_bundle_sha = bundle_digest(bundle_dir)
            except Exception as exc:
                iso_errs.append(f"Bundle contract parse error: {exc}")

        gate("no_plugin_source_in_release_zip", iso_errs, "Source-free ZIP verified")
        prov_errs: list[str] = []
        rec_doc = metadata(extract_dir / "build_record.json", prov_errs)
        prov_doc = metadata(Path(provenance_path) if provenance_path else None, prov_errs)
        compat = compatibility(runtime["waveslib"]) if runtime else None
        if not compat or rec_doc.get("compatibility") != compat:
            prov_errs.append("build_record compatibility mismatch with verified WavesLib/server profile")
        if not prov_doc:
            prov_errs.append("Missing required --provenance JSON file")
        else:
            if prov_doc.get("zip_sha256") != zip_sha:
                prov_errs.append(f"provenance zip_sha256 ({prov_doc.get('zip_sha256')}) != actual ZIP ({zip_sha})")
            for key in ("source_commit", "sdk_commit"):
                if not _HEX40.fullmatch(str(prov_doc.get(key))) or rec_doc.get(key) != prov_doc.get(key):
                    prov_errs.append(f"{key} mismatch or invalid 40-hex commit")
            if prov_doc.get("bundle_sha256") != actual_bundle_sha or rec_doc.get("bundle_sha256") != actual_bundle_sha:
                prov_errs.append("bundle_sha256 mismatch across provenance.json, build_record.json, and bundle")
            if rec_doc.get("build_profile") != "release" or not rec_doc.get("publishable"):
                prov_errs.append("Only publishable release builds can be admitted")

        gate("build_provenance_binding", prov_errs, "Build provenance verified", zip_sha256=zip_sha, bundle_sha256=actual_bundle_sha)
        fx_dir = extract_dir / "fixtures"
        cf_errs, fx_sha, matrix = [], "", []
        fx_doc = metadata(fx_dir / "fixtures_manifest.json", cf_errs)
        reg_errs, reg_sha, caps = [], "", {}
        is_placeholder = bool(runtime) and (runtime["plugin_id"] in PLACEHOLDER_FOURCCS or bool(set(runtime.get("components", ())) & PLACEHOLDER_FOURCCS))
        if registry_path is not None:
            try:
                by_fam, reg_sha = load_registry(Path(registry_path))
                if is_placeholder: reg_errs.append("Template placeholder identity (TPL0) is forbidden in marketplace admission")
                elif runtime.get("plugin_id") not in by_fam: reg_errs.append(f"Unregistered plugin_id {runtime.get('plugin_id')!r}")
                else:
                    entry = by_fam[runtime["plugin_id"]]
                    if bundle_dir is None or entry["bundle"] != bundle_dir.name: reg_errs.append(f"Bundle name mismatch vs registry ({entry['bundle']})")
                    if entry["guid"].lower() != str(runtime.get("guid", "")).lower(): reg_errs.append("LicenseGUID mismatch vs registry")
                    if prov_doc and entry["repository"] != prov_doc.get("repository"): reg_errs.append("Repository mismatch vs registry")
                    routes_rt, caps = runtime["routes"], entry["capabilities"]
                    entries = {r["component"]: r["entry"] for r in routes_rt if r["os"] == "Linux" and r["kind"] == "nsPI"}
                    if entries != entry["components"]: reg_errs.append("Component or Linux nsPI entry mismatch vs registry")
                    if "fixed_sample_rate" in caps:
                        rates = {r["max_sample_rate"] for r in routes_rt} | {fx_doc.get("sample_rate")}
                        if rates != {caps["fixed_sample_rate"]}:
                            reg_errs.append(f"fixed_sample_rate={caps['fixed_sample_rate']} violated by route/fixture rates {rates}")
                    has_sc = any(int(r.get("num_sidechain_inputs", 0)) > 0 for r in routes_rt)
                    if has_sc != bool(caps.get("sidechain", False)):
                        reg_errs.append(f"Sidechain capability mismatch: bundle has_sidechain={has_sc}, registry sidechain={bool(caps.get('sidechain', False))}")
                    if caps.get("stateful") is True and (not routes_rt or any(int(r.get("states", 0)) <= 0 for r in routes_rt)):
                        reg_errs.append("Registry requires stateful=true (States > 0 across all routes)")
            except Exception as exc:
                reg_errs.append(f"Registry error: {exc}")
        elif not is_placeholder:
            reg_errs.append("Non-placeholder release admission requires --registry")
        if require_ledger or ledger_path is not None:
            if ledger_path is None or not Path(ledger_path).is_file(): reg_errs.append("Missing required --ledger releases.json")
            elif runtime:
                ok_led, reason_led = check_ledger_immutability(Path(ledger_path), runtime["plugin_id"], runtime["version"], zip_sha)
                if not ok_led: reg_errs.append(f"Ledger immutability violation: {reason_led}")
        gate("registry_and_ledger_policy", reg_errs, "Registry and ledger policy satisfied",
             registry_sha256=reg_sha, template_placeholder=is_placeholder)

        proc_doc = metadata(extract_dir / "contract/contract.json", cf_errs)
        proc_doc_keep = dict(proc_doc)
        if not runtime or not proc_doc or not fx_doc:
            cf_errs.append("Missing bundle contract, contract/contract.json, or fixtures/fixtures_manifest.json")
        else:
            claimed = proc_doc.pop("contract_sha256", None)
            proc_sha, author_sha = canonical_sha256(proc_doc), proc_doc.get("author_contract_sha256")
            if proc_doc.get("plugin_id") != runtime["plugin_id"] or proc_doc.get("parameters") != [p["name"] for p in runtime["parameters"]]:
                cf_errs.append("Processor identity or parameter order differs from bundle")
            if claimed != proc_sha or not _HEX64.fullmatch(str(author_sha)):
                cf_errs.append("Processor contract digest mismatch or missing author digest")
            if registry_path is not None and "compute" not in proc_doc:
                cf_errs.append("Marketplace admission requires top-level compute in plugin.yaml")
            if "compute" in proc_doc:
                try:
                    compute = validate_compute(proc_doc["compute"])
                    for key in ("topology", "fault_policy"):
                        if key in caps and compute[key] != caps[key]: cf_errs.append(f"compute.{key} differs from registry")
                    if caps.get("async_compute") and not set(compute["backends"]).intersection(_ACCELD):
                        cf_errs.append("Registry requires an async compute backend")
                except ValueError as exc:
                    cf_errs.append(str(exc))
            digests = dict(contract_sha256=runtime["contract_sha256"], bundle_sha256=actual_bundle_sha,
                           processor_contract_sha256=proc_sha, author_contract_sha256=author_sha)
            for key, value in digests.items():
                if rec_doc.get(key) != value or fx_doc.get(key) != value:
                    cf_errs.append(f"Contract/fixture binding mismatch: {key}")
            fx_sha = fx_doc.pop("fixtures_sha256", "")
            if fx_sha != canonical_sha256(fx_doc) or rec_doc.get("fixtures_sha256") != fx_sha:
                cf_errs.append("Fixture manifest digest mismatch")
            if not fx_doc.get("replay_packets"): cf_errs.append("Missing replay packets in fixture manifest")
            try: matrix = [(r["component"], r["entry"], r["sample_rate"]) for r in _routes(runtime, fx_doc.get("sample_rate"))]
            except ValueError as exc: cf_errs.append(str(exc))
            if fx_doc.get("sample_rate") != proc_doc.get("min_sample_rate"):
                cf_errs.append("Fixture sample rate differs from processor contract")
            if fx_doc.get("capacity") != runtime["param_count"]:
                cf_errs.append(f"Fixture parameter capacity ({fx_doc.get('capacity')}) != ParamXML ({runtime['param_count']})")
            route_coefs = {f"{r['component']}_{r['kind']}": int(r["coefs"]) * 4 for r in runtime["routes"]}
            files_map = fx_doc.get("files")
            if not isinstance(files_map, dict) or not files_map:
                cf_errs.append("fixtures_manifest.json: files must be a non-empty object")
                files_map = {}
            for fname, fmeta in sorted(files_map.items()):
                fp = fx_dir / fname
                exp_pkt_bytes = route_coefs.get("_".join(fname.split("_", 2)[:2]))
                if not isinstance(fmeta, dict) or type(fmeta.get("bytes")) is not int:
                    cf_errs.append(f"{fname}: invalid fixture metadata or byte count")
                elif exp_pkt_bytes is None:
                    cf_errs.append(f"{fname}: fixture does not match any declared route")
                elif not fp.is_file():
                    cf_errs.append(f"Missing fixture packet: {fname}")
                elif (size := fp.stat().st_size) != exp_pkt_bytes or size != fmeta["bytes"]:
                    cf_errs.append(f"{fname}: packet byte length {size}, declared {fmeta['bytes']}, expected {exp_pkt_bytes}")
                elif sha256_file(fp) != fmeta.get("sha256"):
                    cf_errs.append(f"{fname}: SHA-256 mismatch vs fixtures_manifest.json")

        topo = (proc_doc_keep.get("compute") or {}).get("topology") if isinstance(proc_doc_keep, dict) else None
        gate("contract_and_fixture_binding", cf_errs, "Contracts and fixtures verified",
             contract_sha256=runtime.get("contract_sha256"), fixtures_sha256=fx_sha, compute_topology=topo)

        bin_errs, elf_ev, ctrl_ev = [], {}, {}
        if not bundle_dir or not runtime:
            bin_errs.append("No valid .bundle found for binary audit")
        else:
            contents = bundle_dir / "Contents"
            linux, windows = ({r["entry"] for r in runtime["routes"] if r["os"] == os_name} for os_name in ("Linux", "Win"))
            if bool(rec_doc.get("xlav_sha256")) != (contents / "Linux64/XLAV").is_file():
                bin_errs.append("XLAV presence differs from build record")
            for image in _images(bundle_dir):
                try:
                    meta = verify_linux_elf(image, strict_glibc=strict_glibc)
                    missing = linux - set(meta["exports"])
                    require(not missing, f"{image.name}: missing Linux route exports {sorted(missing)}")
                    require(meta["sha256"] == rec_doc.get(image.name.lower() + "_sha256"), f"{image.name} digest mismatch")
                    elf_ev[image.name] = meta
                except Exception as exc:
                    bin_errs.append(str(exc))
            try:
                blobs = {p.name: p.read_bytes() for p in _images(bundle_dir)}
                verify_control_dlls(contents / "Win64", runtime["name"], windows, runtime["waveslib"], blobs)
            except Exception as exc:
                bin_errs.append(f"PE inspection error: {exc}")
            if not bin_errs and proc_doc_keep:
                try:
                    ctrl_ev = _run_control_probe(stage, bundle_dir, runtime, proc_doc_keep)
                except Exception as exc:
                    bin_errs.append(f"Control-plane admission error: {exc}")
        gate("elf_and_pe_static_gate", bin_errs, "ELF isolation, Win64 ASLR/.reloc shell, and control-plane probe verified",
             elfs=elf_ev, nsPI=matrix, control_probe=ctrl_ev)

        eff_limits = {**_topology_limits(topo), **(cycle_limits or {})}
        if not run_rt_replay:
            rt = dict(status="untested", summary="Skipped by caller", evidence={})
        elif bin_errs or cf_errs:
            rt = dict(status="blocked", summary="Blocked by binary/contract error", evidence={})
        else:
            rt = _compile_and_run_linux_replay(stage, bundle_dir, runtime, fx_dir, cycle_limits=eff_limits, physical_sgs=physical_sgs, peak_recheck=peak_recheck)
        checks.append(dict(id="linux_rt_preload_and_tempo_replay", required=True, **rt))
        diagnostic = not run_rt_replay or not _release_limits(eff_limits, topo)
        if rt["status"] == "passed" and not diagnostic:
            try: validate_rt_evidence(dict(checks=checks))
            except ValueError as exc: checks[-1].update(status="failed", summary=str(exc))

    req_not_passed = [c["id"] for c in checks if c["status"] != "passed"]
    admitted = not req_not_passed and not diagnostic
    qual_stage = "offline_ok" if is_placeholder else "release_verified"
    if not admitted:
        qual_stage = "diagnostic_only" if diagnostic else "failed"

    provenance_out = {
        "plugin_id": runtime.get("plugin_id") or prov_doc.get("plugin_id", ""),
        "version": runtime.get("version") or prov_doc.get("version", ""),
        "source_commit": prov_doc.get("source_commit", ""), "sdk_commit": prov_doc.get("sdk_commit", ""),
        "build_profile": rec_doc.get("build_profile", ""), "bundle_sha256": actual_bundle_sha,
        "zip_sha256": zip_sha, "contract_sha256": runtime.get("contract_sha256", ""),
        "author_contract_sha256": rec_doc.get("author_contract_sha256", ""),
        "processor_contract_sha256": rec_doc.get("processor_contract_sha256", ""),
        "fixtures_sha256": fx_sha, "verifier_sha": v_sha, "policy_rev": POLICY_REV,
        "registry_sha256": reg_sha or None, "verification_scope": "baseline_template" if is_placeholder else "release",
    }
    if not is_placeholder and admitted:
        if missing_12 := [k for k in PROVENANCE_12_FIELDS if not provenance_out.get(k)]:
            admitted, qual_stage = False, "failed"
            req_not_passed.append(f"missing_provenance_fields:{','.join(missing_12)}")

    return {
        "schema": 3, "architecture": "openwsg-pure-server", "admitted": admitted,
        "qualification_stage": qual_stage, "stage_qualified": False, "physical": False,
        "provenance": provenance_out, "compatibility": compat if admitted else None,
        "summary": {"total_checks": len(checks), **{s: sum(c["status"] == s for c in checks) for s in ("passed", "failed", "blocked")},
                    "required_not_passed": req_not_passed},
        "checks": checks,
    }
