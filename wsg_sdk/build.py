"""Pure SoundGrid Server Linux Single-Host Builder (`wsg_sdk/build.py`)."""
from __future__ import annotations

import csv, hashlib, json, os, re, shutil, struct, subprocess as sp, sys, tempfile
from pathlib import Path
from typing import Any
from xml.etree import ElementTree as ET
import yaml

from . import SDK_ROOT, VERSION
from .model import (
    MIN_WAVES, canonical_sha256, compatibility, git_head, load_registry, platform_profile,
    waves_dependency, waveslib_profile, parse_plugin_project, sha256_bytes, sha256_file, verify_sdk_lock,
)
from .resources import UniqueMap, read_xml, registration, require

XLMC_FLAGS = ["-march=x86-64", "-mno-avx", "-mno-avx512f"]
AVX_FLAGS = ["-march=x86-64", "-mavx", "-mno-avx2", "-mno-fma", "-mno-avx512f"]
AVX2_FLAGS = ["-march=x86-64", "-mavx2", "-mfma", "-mf16c", "-mno-avx512f"]
_V17_PLATFORM = platform_profile(MIN_WAVES)
ALLOWED_DT_NEEDED = tuple(_V17_PLATFORM["allowed_dt_needed"])
SG17_SERVER_GLIBC = tuple(_V17_PLATFORM["server_glibc_max"])
FORBIDDEN_IMPORTS = frozenset("""
    pthread_create pthread_spin_lock pthread_mutex_timedlock pthread_cond_wait pthread_cond_timedwait
    sem_wait sem_timedwait sched_yield dlopen dlmopen dlsym shm_open shm_unlink _dl_find_object __cxa_throw
    arc4random arc4random_buf getrandom aligned_alloc posix_memalign memalign valloc pvalloc brk sbrk
    fork vfork clone clone3 system popen execve execvp syscall
    fopen fopen64 freopen fread fwrite sleep usleep nanosleep clock_nanosleep
    poll ppoll select pselect epoll_create epoll_create1 epoll_wait epoll_pwait
    socket socketpair connect bind listen accept accept4 send sendto sendmsg recv recvfrom recvmsg
""".split())
WIN_STUB_MAX_BYTES = 131072
CONTROL_SOURCE_NAMES: tuple[str, ...] = (
    "static_runtime.cpp", "control_entry.cpp", "lab.cpp", "proxy_dpi.cpp",
    "proxy_registry.cpp", "proxy_transaction.cpp",
    "proxy_telemetry.cpp", "proxy_commands.cpp", "proxy_ui.cpp", "proxy_input.cpp",
)
MINGW_PE_FLAGS = ["-Wl,--no-insert-timestamp", "-Wl,--dynamicbase", "-Wl,--high-entropy-va", "-Wl,--nxcompat"]


def _image_base(family: str, role: str) -> str:
    """Derive a distinct deterministic 64-bit ASLR-friendly preferred ImageBase per (FourCC, role)."""
    h = int.from_bytes(hashlib.sha256(f"{family}:{role}".encode("ascii")).digest()[:4], "little")
    slot = 2 * (h % 2048) + int(role != "control")
    return hex(0x200000000 + slot * 0x02000000)


def _cstr(buf: bytes, off: int) -> str:
    end = buf.find(b"\0", off)
    require(end >= 0, f"Invalid string table offset {off}")
    return buf[off:end].decode("ascii", errors="replace")


def _verify_xlav(path: Path) -> None:
    asm = _run(["objdump", "-d", "-w", str(path.resolve())], path.parent).stdout
    insn = r"^[ \t]*[0-9a-f]+:[ \t]+"
    require(re.search(insn, asm, re.M), f"{path.name}: objdump found no instructions")
    if bad := re.search(insn + r"(?:62\s|[^#<\n]*%(?:zmm\d+|k[0-7])\b).*", asm, re.M):
        raise ValueError(f"{path.name}: forbidden AVX-512 instruction: {bad[0].strip()}")


def verify_linux_elf(path: Path, expected_exports: set[str] | None = None, target_glibc=SG17_SERVER_GLIBC,
                     *, strict_glibc: tuple[int, ...] | None = None) -> dict[str, Any]:
    """Audit ELF64 and disassemble XLAV. Optional ABI limits can only tighten the server baseline."""
    path = Path(path)
    raw = path.read_bytes()
    require(len(raw) >= 64 and raw[:6] == b"\x7fELF\x02\x01", f"{path.name}: not a 64-bit little-endian ELF")
    kind, machine, ph, sh, phsize, phnum, shsize, shnum, names = struct.unpack_from("<16xHH12xQQ6x5H", raw)
    require(kind == 3 and machine == 62, f"{path.name}: expected x86-64 ET_DYN shared object")
    for i in range(phnum):
        require(struct.unpack_from("<I", raw, ph + i * phsize)[0] != 3, f"{path.name}: unexpected PT_INTERP")
    sections = {}
    shstr_off, shstr_sz = struct.unpack_from("<QQ", raw, sh + names * shsize + 24)
    shstr = raw[shstr_off:shstr_off + shstr_sz]
    for i in range(shnum):
        name, off, size = struct.unpack_from("<I20xQQ", raw, sh + i * shsize)
        sections[_cstr(shstr, name)] = memoryview(raw)[off:off + size]
    require({".dynamic", ".dynsym", ".dynstr"} <= sections.keys(), f"{path.name}: missing .dynamic/.dynsym/.dynstr")
    dynstr, symbolic, needed = bytes(sections[".dynstr"]), False, []
    for d_tag, d_val in struct.iter_unpack("<qQ", sections[".dynamic"]):
        if d_tag == 0: break
        if d_tag == 1: needed.append(_cstr(dynstr, d_val))
        elif d_tag == 16 or (d_tag == 30 and d_val & 2): symbolic = True
    disallowed_needed = sorted(set(needed) - set(ALLOWED_DT_NEEDED))
    require(not disallowed_needed, f"{path.name}: disallowed DT_NEEDED {disallowed_needed}")
    require(symbolic, f"{path.name}: missing DT_SYMBOLIC / DF_SYMBOLIC isolation flag")

    exports: set[str] = set()
    for offset, info, other, index in struct.iter_unpack("<IBBH16x", sections[".dynsym"]):
        name = _cstr(dynstr, offset)
        if index == 0:
            symbol = name.partition("@")[0]
            require(symbol not in FORBIDDEN_IMPORTS and not symbol.startswith("__isoc23_"),
                    f"{path.name}: forbidden undefined symbol {name}")
        elif info >> 4 in (1, 2) and other & 3 in (0, 3) and info & 15 == 2 and offset:
            exports.add(name)
    versions, vr, pos = {}, sections.get(".gnu.version_r", b""), 0
    while pos < len(vr):
        count, lib, aux, step = struct.unpack_from("<2xHIII", vr, pos)
        aux += pos
        for _ in range(count):
            offset, next_aux = struct.unpack_from("<8xII", vr, aux)
            version = _cstr(dynstr, offset)
            require(re.fullmatch(r"GLIBC_\d+(?:\.\d+)*", version),
                    f"{path.name}: disallowed non-GLIBC symbol version {version} ({_cstr(dynstr, lib)})")
            versions[version] = tuple(map(int, version[6:].split(".")))
            if not next_aux: break
            aux += next_aux
        if not step: break
        pos += step
    limit = min(SG17_SERVER_GLIBC, target_glibc, strict_glibc or SG17_SERVER_GLIBC)
    max_glibc = max(versions, key=versions.get, default=None)
    require(not max_glibc or versions[max_glibc] <= limit,
            f"{path.name}: requires {max_glibc}, exceeds target GLIBC_{'.'.join(map(str, limit))}")
    if expected_exports is not None:
        require(exports == set(expected_exports),
                f"{path.name}: ELF export mismatch: got {sorted(exports)}, expected {sorted(expected_exports)}")
    if path.name == "XLAV":
        _verify_xlav(path)
    return {"sha256": sha256_bytes(raw), "bytes": len(raw), "exports": sorted(exports), "needed": sorted(needed),
            "dt_symbolic": symbolic, "glibc_versions": sorted(versions, key=versions.get), "max_glibc_version": max_glibc}


def expected_control_exports(waveslib: str = MIN_WAVES) -> set[str]:
    p = waveslib_profile(waveslib)
    with (SDK_ROOT / "docs" / (p["export_profile"] + ".csv")).open(encoding="utf-8-sig") as f:
        return ({r["export_name"] for r in csv.DictReader(f)} | set(p.get("add", ()))) - set(p.get("remove", ()))


def inspect_pe(dll_path: Path, *, waveslib: str | None = None) -> tuple[set[str], list[str]]:
    """Pure-stdlib PE32+ x86-64 export, import, ASLR/NX, and `.reloc` reader."""
    raw = Path(dll_path).read_bytes()
    require(len(raw) >= 0x100 and raw[:2] == b"MZ", f"{dll_path.name}: invalid MZ header")
    pe_off, = struct.unpack_from("<I", raw, 0x3C)
    require(pe_off + 24 < len(raw) and raw[pe_off:pe_off + 4] == b"PE\x00\x00", f"{dll_path.name}: invalid PE signature")
    machine, num_sec, _ts, _psym, _nsym, opt_sz, chars = struct.unpack_from("<HHIIIHH", raw, pe_off + 4)
    opt_off = pe_off + 24
    magic, = struct.unpack_from("<H", raw, opt_off)
    require(machine == 0x8664 and magic == 0x20B and bool(chars & 0x2000), f"{dll_path.name}: expected x86-64 PE32+ DLL")
    dll_chars, = struct.unpack_from("<H", raw, opt_off + 70)
    num_rva, = struct.unpack_from("<I", raw, opt_off + 108)
    sec_off = opt_off + opt_sz
    secs = [struct.unpack_from("<8x4I", raw, sec_off + i * 40) for i in range(num_sec)]

    def rva_to_off(rva: int) -> int:
        for vsz, vrva, rsz, rptr in secs:
            if vrva <= rva < vrva + max(vsz, rsz):
                return rptr + (rva - vrva)
        raise ValueError(f"{dll_path.name}: unmapped RVA 0x{rva:x}")

    def directory(index: int) -> int | None:
        if index < num_rva:
            addr, size = struct.unpack_from("<II", raw, opt_off + 112 + index * 8)
            if addr and size:
                return rva_to_off(addr)
        return None

    require(not (chars & 0x0001) and (dll_chars & 0x0160) == 0x0160 and directory(5) is not None,
            f"{dll_path.name}: missing ASLR DYNAMIC_BASE/HIGH_ENTROPY_VA/NX_COMPAT or .reloc table")
    exps, imps = set(), []
    if (eoff := directory(0)) is not None:
        count, names = struct.unpack_from("<I4xI", raw, eoff + 24)
        start = rva_to_off(names)
        for i in range(count):
            addr, = struct.unpack_from("<I", raw, start + i * 4)
            exps.add(_cstr(raw, rva_to_off(addr)))
    if (ioff := directory(1)) is not None:
        for pos in range(ioff, len(raw) - 19, 20):
            ilt, name_rva, iat = struct.unpack_from("<I8xII", raw, pos)
            if not (ilt or name_rva or iat): break
            if name_rva: imps.append(_cstr(raw, rva_to_off(name_rva)))
    if waveslib is not None:
        p, expected = waveslib_profile(waveslib), expected_control_exports(waveslib)
        require(exps == expected, f"Control DLL WP export mismatch: {sorted(exps ^ expected)}")
        binding = "|".join((waveslib, p["dll_name"], p["cpp_ns_tag"], p["gs_ns_tag"]))
        records = [raw[off:off + size] for i, (size, _, _, off) in enumerate(secs)
                   if raw[sec_off + i * 40:sec_off + i * 40 + 8] == b".wsgbind"]
        expected_b = b"OPENWSG_WAVESLIB_BIND=" + binding.encode("ascii") + b"\0"
        require(len(records) == 1 and records[0] == expected_b.ljust(len(records[0]), b"\0"), f"PE binding mismatch: {waveslib}")
    return exps, sorted(imps)


def verify_embedded_elfs(dll_path: Path, expected_blobs: dict[str, bytes]) -> dict[str, str]:
    pe_bytes, verified = dll_path.read_bytes(), {}
    for label, elf_blob in sorted(expected_blobs.items()):
        require(len(elf_blob) >= 64 and elf_blob[:6] == b"\x7fELF\x02\x01", f"Invalid {label} ELF blob")
        require(elf_blob in pe_bytes, f"{dll_path.name}: embedded {label} ELF payload missing or corrupted")
        verified[label] = sha256_bytes(elf_blob)
    return verified


def verify_control_dlls(win64, name, entries, waveslib, blobs):
    stub, main = win64 / "GenericMultiCoreProcessor.dll", win64 / f"{name}.dll"
    require(not (win64 / "AVXProcessor.dll").exists(), "AVXProcessor.dll is forbidden in Pure Server SDK")
    require(stub.stat().st_size <= WIN_STUB_MAX_BYTES, f"Win64 stub DLL exceeds {WIN_STUB_MAX_BYTES} B")
    exports, stub_imports = inspect_pe(stub)
    require(exports == set(entries), "Win64 stub route export mismatch")
    _, main_imports = inspect_pe(main, waveslib=waveslib)
    require(not any(i.lower().startswith("libstdc++") for i in stub_imports + main_imports), "Win64 DLL imports C++ runtime")
    return verify_embedded_elfs(main, blobs)


def _resolve_toolchains() -> dict[str, str]:
    require(sys.platform.startswith("linux"),
            "OpenWSG Pure Server SDK builds exclusively on Linux (native gcc/g++ + MinGW cross-compiler)")
    lin_cc, lin_cxx = os.environ.get("WSG_LINUX_CC", "gcc"), os.environ.get("WSG_LINUX_CXX", "g++")
    mingw_cc = os.environ.get("WSG_MINGW_CC") or shutil.which("x86_64-w64-mingw32-gcc") or ""
    mingw_cxx = os.environ.get("WSG_MINGW_CXX") or shutil.which("x86_64-w64-mingw32-g++") or ""
    for label, tool in (("Linux CC", lin_cc), ("Linux CXX", lin_cxx), ("MinGW CC", mingw_cc), ("MinGW CXX", mingw_cxx)):
        require(bool(tool) and (shutil.which(tool) is not None or Path(tool).is_file()),
                f"Missing {label} compiler ({tool!r}); install g++-mingw-w64-x86-64 or set WSG_MINGW_CXX")
    return {"lin_cc": lin_cc, "lin_cxx": lin_cxx, "mingw_cc": mingw_cc, "mingw_cxx": mingw_cxx}


def _run(cmd: list[str], cwd: Path, timeout: int = 240) -> sp.CompletedProcess[str]:
    res = sp.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)
    if res.returncode != 0:
        raise RuntimeError(f"Build command failed (rc={res.returncode}): {' '.join(cmd)}\n"
                           f"STDOUT:\n{res.stdout[-2500:]}\nSTDERR:\n{res.stderr[-2500:]}")
    return res


def _request(x):
    return f"{{0x{int.from_bytes(x['space'].encode('ascii'), 'big'):x}u,{x['size']}u,{x['access']}u,{int(x['cyclic'])}u}}"


def _emit_direct_contracts(m: dict[str, Any]) -> tuple[str, str]:
    decls = ["#pragma once", '#include "native/wsg_route.h"',
             "#if defined(WSG_LINUX_XLMC_EXPERIMENTAL) || defined(WSG_LINUX_XLAV_EXPERIMENTAL)",
             "#define SFWP_CONTRACT_LINUX 1", "#else", "#define SFWP_CONTRACT_WINDOWS 1", "#endif",
             "#if defined(PROJECT_COEFFICIENTS) || defined(PROJECT_HISTORY) || defined(PROJECT_ENCODER)",
             "#define SFWP_ROUTE_LAYOUTS 1", "#endif"]
    bindings: list[str] = []
    for row in m["routes"]:
        c, k = row["component"], row["kind"]
        suffix = f"{c}_{k}"
        coef, hist = f"SfCoef_{suffix}", f"SfState_{suffix}"
        w_coefs, w_states, w_rate, w_ext = row["Coefs"], row["States"], row["MaxSampleRate"], row["external"]
        for key, alias, layout, empty in (("Coefs", coef, "Coefficients", "PROJECT_COEF_FREE"),
                                           ("States", hist, "History", "PROJECT_STATELESS")):
            if row[key] == 0:
                decls += [f"#ifndef {empty}", f"#error {c}/{k}: {key}==0 requires {empty}", "#endif"]
            else:
                decls += ["#ifdef SFWP_ROUTE_LAYOUTS", f"typedef PROJECT_{layout.upper()}({c},{k}) {alias};",
                          "#else", f"typedef Project{layout} {alias};", "#endif",
                          f'WSG_STATIC_ASSERT(sizeof({alias})=={row[key]}ull*4,"{c}/{k}: {key} mismatch");']
        if w_ext:
            decls.append(f"static const WsgWin17RequestFields SfExternal_{suffix}[]={{" + ",".join(map(_request, w_ext)) + "};")
        vals = [int.from_bytes(c.encode("ascii"), "big"), int.from_bytes(k.encode("ascii"), "big"), 0, w_rate,
                row["NumInputs"] - row["NumSideChainInputs"], row["NumSideChainInputs"], row["NumOutputs"], w_coefs, w_states, 0]
        cfg_str = ",".join(f"{n}u" for n in vals) + f',"{row["ProcessFunctionName"]}","{row["linux_entry"]}"'
        cfg_str += f",{len(w_ext)}u,SfExternal_{suffix}" if w_ext else ",0u,nullptr"
        if w_coefs == 0:
            bindings.append(f"{{{{{cfg_str},nullptr}},1u,encodeEmpty}},")
        else:
            bindings += [f"{{{{{cfg_str},nullptr}},alignof({coef}),", "#ifdef SFWP_ROUTE_LAYOUTS",
                         f"encodeRecord<{coef},PROJECT_ENCODER({c},{k})>", "#else", "encodeRecord<ProjectCoefficients>", "#endif", "},"]
    return "\n".join(decls) + "\n", "\n".join(bindings) + "\n"


def _emit_profile_and_desc(m: dict[str, Any]) -> tuple[str, str, str, str]:
    q, p = json.dumps, waveslib_profile(m["dependency"])
    vendor, params = m["vendor"], m["params"]
    short_name = m["name"].removeprefix(vendor + " ") or m["name"]
    params_lit = ",".join("{" + ",".join(q(x) for x in (*val, -1)) + "}" for val in params.values())
    rects_lit = ",".join("{" + ",".join(map(str, m["rects"][ident])) + "}" for ident in params)
    exp_lit = q(m["expand"]) if m["expand"] else "nullptr"
    delay = "defaultDelay" if m["direct"] else "0"
    desc_vals = ",".join([q(short_name), q(vendor), q(m["mono"]), q(m["stereo"]), str(len(params)), delay, "knobs", exp_lit])
    max_ch = max(r["NumOutputs"] for r in m["routes"])
    decl = f"static constexpr unsigned maxChannels={max_ch}u;"
    enum = block_checks = block_kernels = ""
    if m["block"]:
        words, coefs = m["routes"][0]["States"], m["routes"][0]["Coefs"]
        enum = "    enum { " + ",".join(f"{k}={i}" for i, k in enumerate(params)) + " };\n"
        decl = f"static constexpr size_t stateBytes={max(1, words) * 4}ull;"
        checks, kernels = [], []
        for key, shapes in m["linux_kernels"].items():
            i, o, s, rate = shapes[0]
            kernels.append(f"SF_BLOCK_KERNEL({key},{i},{s},{o},{rate})")
            checks += ["#ifdef PROJECT_ACCEPTS", f'static_assert(PROJECT_ACCEPTS({key},{i},{s},{o},{rate}),"unsupported {key}");', "#endif"]
        checks.append(f"static_assert(sizeof(Effect)=={words}*4 && sizeof(SfParams)=={coefs}*4);")
        block_checks, block_kernels = "\n".join(checks) + "\n", "\n".join(kernels) + "\n"
    plugin_desc = (
        f"struct NativeDescription {{\n{enum}"
        f"    inline static constexpr SfParam knobs[]={{{params_lit}}};\n"
        f"    inline static constexpr SfDescriptor descriptor={{{desc_vals}}};\n"
        f"    inline static constexpr SfRect bounds={{0,0,{m['height']},{m['width']}}};\n"
        f"    inline static constexpr SfRect rects[]={{{rects_lit}}};\n    {decl}\n}};\n"
    )
    ext_all, ext_refs = [], []
    for r in m["routes"]:
        ext_refs.append((len(ext_all), len(r["external"])))
        ext_all.extend(r["external"])
    records = ",\n".join(map(_request, ext_all))
    rows = ",\n".join(
        f'{{"{r["component"]}","{r["family"]}",0x{int.from_bytes(r["kind"].encode("ascii"), "big"):x}U,'
        f'"{r["ProcessFunctionName"]}",{r["resID"]},{r["States"]},{r["MaxSampleRate"]},'
        f'{r["NumSideChainInputs"]},{r["NumInputs"]-r["NumSideChainInputs"]},{r["NumOutputs"]},{r["Coefs"]},'
        f'0x{int.from_bytes(r["component"].encode("ascii"), "big"):x}U,{ref[0]}u,{ref[1]}u}}'
        for r, ref in zip(m["routes"], ext_refs, strict=True)
    )
    schema, fingerprints = hashlib.sha256(), []
    for ident, (_, units, lo, hi, _, step) in params.items():
        flds: list[Any] = [ident, units, lo, hi, step]
        if m["scales"][ident] != "linear": flds.append(m["scales"][ident])
        schema.update((json.dumps(flds, separators=(",", ":")) + "\n").encode("ascii"))
        fingerprints.append(schema.hexdigest())
    profile_inc = (
        f'#pragma once\n#define SF_TAG {q(p["cpp_ns_tag"])}\n#define SF_PROFILE_VERSION {q(m["dependency"])}\n'
        f'#define SF_PROFILE_DLL {q(p["dll_name"])}\n#define SF_PROFILE_LIB L"" SF_PROFILE_DLL\n'
        f'#define SF_GS_TAG {q(p["gs_ns_tag"])}\n#define SF_RETURN_MEMOBJ {int(p.get("return_memobj", False))}\n'
        f'#define SF_FAMILY {q(m["family"])}\n#define SF_VENDOR {q(vendor)}\n'
        f'#define SF_PLUGIN_NAME {q(m["name"])}\n#define SF_PLUGIN_VERSION {q(m["version"])}\n'
        f'#define SF_ROUTE_LAYOUT_DIGEST "{m["route_layout_sha256"]}"\n#define SFWP_HAS_PARAMETER_SCHEMA 1\n'
        f'#define SFWP_MIN_SAMPLE_RATE {m["min_sample_rate"]}\n#define SF_TIER2_ASSET_COUNT {len(m["tier2_assets"])}u\n'
        "#ifdef SFWP_TIER2_ASSETS\n#include \"tier2_assets.inc\"\n#endif\nnamespace sfproject {\n"
        f"inline constexpr const char* schemas[]={{{','.join(map(q, fingerprints))}}};\n"
        "struct Route { const char *component; const char *family; unsigned kind; const char *entry; "
        "int resource,states,maxRate,side,mainInputs,outputs,coefs; unsigned id,externalStart,externalCount; };\n"
        f"inline constexpr WsgWin17RequestFields memoryRequests[]={{{records or '{}'}}};\n"
        f"inline constexpr bool hasExternal={str(bool(ext_all)).lower()};\n"
        f"inline constexpr Route routes[]={{{rows}}};\ninline constexpr unsigned maxOutputs={max_ch}u;\n"
        "inline const Route* lookup(unsigned id,unsigned kind) {\n"
        "    for(const auto &r:routes)if(id==r.id && kind==r.kind)return &r;\n    return nullptr;\n}\n"
        "inline const Route* find(const std::string &id,unsigned kind) {\n"
        "    for(const auto &r:routes)if(id==r.component && kind==r.kind)return &r;\n    return nullptr;\n}\n}\n"
    )
    if m["assets"]:
        profile_inc += f'#define SF_RESOURCE_DIGEST "{m["assets"]["id"]}"\n'
    if m["assets"] or any(sc != "linear" for sc in m["scales"].values()):
        stamp = canonical_sha256([m["family"], fingerprints[-1], m["assets"].get("id")])
        profile_inc += f'#define SF_STATE_TRAILER "{stamp}"\n'
    return profile_inc, plugin_desc, block_checks, block_kernels


def _emit_assets_header_and_asm(stage_proc: Path, assets: dict[str, Any]) -> list[str]:
    if not assets: return []
    h_lines, asm_lines = ["#pragma once", "#include <stdint.h>", "namespace embedded {"], [".section .rodata"]
    (stage_proc / "assets").mkdir(exist_ok=True)
    for name, item in sorted(assets["items"].items()):
        data = Path(item["path"]).read_bytes()
        require(sha256_bytes(data) == item["sha256"], f"Asset {name} changed during build")
        rel_asset = f"assets/{item['file']}"
        (stage_proc / rel_asset).write_bytes(data)
        label = f"sfwp_asset_{name}"
        h_lines.append(
            f"namespace asset_{name} {{ inline constexpr unsigned version={item['version']}u; "
            f"inline constexpr uint32_t shape[]={{{len(data)}}}; inline constexpr char id[]=\"{item['sha256']}\"; "
            f"inline constexpr uint32_t bytes={len(data)}u; "
            f'extern "C" {{ alignas(32) extern const unsigned char {label}[{len(data)}]; }} '
            f"inline constexpr auto &values={label}; }}")
        asm_lines += [".balign 32", f".global {label}", f".hidden {label}", f".type {label},@object",
                      f"{label}:", f'.incbin "{rel_asset}"', f".size {label},.-{label}"]
    h_lines.append("}")
    asm_lines.append('.section .note.GNU-stack,"",@progbits')
    _source(stage_proc / "project_assets.hpp", "\n".join(h_lines) + "\n")
    _source(stage_proc / "assets.S", "\n".join(asm_lines) + "\n")
    return ["assets.S"]


def _source(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="ascii", newline="\n")


def _write_json(path: Path, doc: Any) -> bytes:
    data = (json.dumps(doc, indent=2) + "\n").encode("utf-8")
    path.write_bytes(data)
    return data


def _cc_path(path: Path, win_exe: bool) -> str:
    p = str(path.resolve())
    return sp.check_output(["wslpath", "-m", p], text=True).strip() if (win_exe and os.name != "nt") else p


def _plugin_include_flags(m: dict[str, Any], win_exe: bool = False) -> list[str]:
    dirs = dict.fromkeys([".", *m["cfg"]["dsp"].get("include_dirs", ())])
    return [f"-I{_cc_path(m['repo_dir'] / d, win_exe)}" for d in dirs]


def _write_parameter_ids(stage: Path, m: dict[str, Any]) -> None:
    stage.mkdir(parents=True, exist_ok=True)
    if m.get("direct"):
        ids = ",".join(f"{k}={i}" for i, k in enumerate(m["params"]))
        _source(stage / "parameter_ids.h", f"#pragma once\nenum {{ {ids}, PROJECT_PARAMETER_COUNT }};\n")


def _find_layout_header(stage: Path, repo: Path, dsp: dict[str, Any]) -> Path:
    for cand in (stage / "layout.h", *((repo / d / "layout.h").resolve() for d in dict.fromkeys([".", *dsp.get("include_dirs", ())]))):
        if cand.is_file():
            return cand
    raise FileNotFoundError(f"Missing required direct-mode layout.h in {repo}")


def _direct_headers(stage: Path, m: dict[str, Any]) -> None:
    layout_p = _find_layout_header(stage, m["repo_dir"], m["cfg"]["dsp"])
    if layout_p != stage / "layout.h":
        shutil.copyfile(layout_p, stage / "layout.h")
    contract, bindings = _emit_direct_contracts(m)
    _source(stage / "route_contract.h", contract)
    _source(stage.parent / "route_bindings.inc", bindings)
    lines = ['#include "native/wsg_process.h"', '#include "parameter_ids.h"', '#include "layout.h"',
             '#include "route_contract.h"', '#ifdef __cplusplus', 'extern "C" {', '#endif']
    for name, shapes in m["linux_kernels"].items():
        lines += [f"WSG_PUBLIC WsgProcess {name};", "#ifdef PROJECT_LINUX_LIFECYCLE",
                  f"WSG_PUBLIC WsgLinuxAuxiliary {name}_Alloc;", f"WSG_PUBLIC WsgLinuxAuxiliary {name}_Dealloc;", "#endif"]
        for mi, no, sc, fs in shapes:
            lines += ["#ifdef PROJECT_ACCEPTS", f'WSG_STATIC_ASSERT(PROJECT_ACCEPTS({name},{mi},{sc},{no},{fs}),"unsupported {name}");', "#endif"]
    lines.append("#ifdef SFWP_PROCESSOR_UNIT")
    for alias, fn in m["linux_aliases"].items():
        lines.append(f'extern WsgProcess {alias} __attribute__((alias("{fn}"),visibility("default")));')
    lines += ["#endif", "#ifdef __cplusplus", "}", "#endif"]
    _source(stage / "entries.h", "\n".join(lines) + "\n")


def _linux_images(m, tc, tmp, output, strict_glibc):
    dsp, repo, stage = m["cfg"]["dsp"], m["repo_dir"], tmp / "processor"
    compat = SDK_ROOT / "runtime/linux/glibc_compat.h"
    inc_flags = _plugin_include_flags(m)
    common = ["-Wall", "-Wextra", "-Werror", "-O2", "-ffp-contract=off", "-fno-fast-math", "-fno-math-errno",
              "-fPIC", "-fvisibility=hidden", f"-I{SDK_ROOT / 'include'}", "-I.", "-include", str(compat), "-fno-exceptions"]
    cc, cxx = [tc["lin_cc"], "-std=c11"], [tc["lin_cxx"], f"-std=c++{m['cxx_standard']}", "-fvisibility-inlines-hidden", "-fno-rtti"]
    link = ["-shared", "-Wl,-Bsymbolic", "-Wl,--exclude-libs,ALL", "-Wl,--no-undefined", "-lm"]
    static = ["-static-libstdc++", "-static-libgcc"]
    exports, reports = set(m["linux_kernels"]), {}
    if m["direct"]:
        exports.update(m["linux_aliases"])
        layout = _find_layout_header(stage, repo, dsp).read_text(encoding="utf-8", errors="replace")
        if re.search(r"^\s*#\s*define\s+PROJECT_LINUX_LIFECYCLE\b", layout, re.M):
            exports |= {f"{fn}_{sfx}" for fn in exports for sfx in ("Alloc", "Dealloc")}
        assets = _emit_assets_header_and_asm(stage, m["assets"])
        units = [str(dsp["entry"]), *map(str, dsp.get("sources", ()))]
        defines = {**(dsp.get("defines") or {}), **(m["profile_meta"].get("defines") or {})}
        extra = [*inc_flags, *(f"-D{k}={v}" for k, v in sorted(defines.items()))]
        cxx.append("-fno-gnu-unique")
    xlav = AVX2_FLAGS if dsp.get("xlav_isa") == "avx2" else AVX_FLAGS
    for image in (("XLMC", "XLAV") if m["xlav"] else ("XLMC",)):
        arch = xlav if image == "XLAV" else XLMC_FLAGS
        out = output / image
        if m["direct"]:
            flags = [*common, f"-DWSG_LINUX_{image}_EXPERIMENTAL"]
            for lang, cmd in (("c", cc), ("c++", cxx)):
                _run([*cmd, *arch, *flags, *inc_flags, "-x", lang, "-fsyntax-only", "entries.h"], stage)
            objects, has_cpp = [], False
            for idx, rel in enumerate(units):
                src = (repo / rel).resolve(strict=True)
                cpp = src.suffix in (".cpp", ".cc", ".cxx", ".C")
                has_cpp |= cpp
                override = (dsp.get("isa_overrides") or {}).get(rel) if image == "XLAV" else None
                isa = {"x86-64": XLMC_FLAGS, "avx": AVX_FLAGS, "avx2": AVX2_FLAGS}.get(override, arch)
                entry = [] if idx else ["-DSFWP_PROCESSOR_UNIT", "-include", "entries.h"]
                objects.append(f"{image}_u{idx}.o")
                _run([*(cxx if cpp else cc), *isa, *flags, *extra, *entry, "-c", str(src), "-o", objects[-1]], stage)
            for asm in assets:
                objects.append(f"{image}_assets.o")
                _run([tc["lin_cc"], *arch, "-c", asm, "-o", objects[-1]], stage)
            libs = [f"-l{lib}" for lib in dsp.get("libraries", ())]
            _run([tc["lin_cxx" if has_cpp else "lin_cc"], *objects, *libs, "-fPIC", "-fvisibility=hidden",
                  *(static if has_cpp else []), *link, "-o", str(out)], stage)
        else:
            capacity = [] if m["capacity"] == 16 else [f"-DSFWP_PROJECT_CAPACITY={m['capacity']}"]
            _run([*cxx, *arch, *common, "-DSFWP_BLOCK_EFFECT", "-Icontrol_src", "-Iprocessor", *inc_flags, *capacity,
                  "control_src/block_linux_entry.cpp", *static, *link, "-o", str(out)], tmp)
        reports[image] = verify_linux_elf(out, exports, strict_glibc=strict_glibc)
    return reports


def build_plugin(
    repo_dir: Path, out_dir: Path, *, profile: str = "release", waveslib: str | None = None,
    registry_path: Path | None = None, ledger_path: Path | None = None,
    pack_zip: bool = False, verify_negatives: bool = False, strict_glibc: tuple[int, ...] | None = None,
) -> dict[str, Any]:
    """Build `.bundle` + `build_record.json` (and optional `-release.zip` + `provenance.json`) on Linux."""
    repo_dir, out_dir = Path(repo_dir).resolve(strict=True), Path(out_dir).resolve()
    info = read_xml(repo_dir / "Contents/Info.xml", "PluginInfoDefault")
    baseline = waves_dependency(info, waveslib)
    tc = _resolve_toolchains()
    if (repo_dir / "sdk_lock.json").is_file():
        verify_sdk_lock(SDK_ROOT, repo_dir / "sdk_lock.json")
    require(not pack_zip or profile == "release", "--pack-zip is only allowed for --profile release")
    build_dir, contract_dir = out_dir / "build", out_dir / "contract"
    for d in (build_dir, contract_dir):
        if d.exists(): shutil.rmtree(d)
        d.mkdir(parents=True)

    # Stage all compiler temporaries in Linux native /tmp (never on DrvFS / out_dir).
    with tempfile.TemporaryDirectory(prefix="wsg-stage-") as td:
        tmp = Path(td)
        staged_contents = shutil.copytree(repo_dir / "Contents", tmp / "Contents_src")
        raw_cfg = yaml.load((repo_dir / "plugin.yaml").read_text(encoding="utf-8"), Loader=UniqueMap)
        pmeta = (raw_cfg.get("profiles") or {}).get(profile) or {}
        if "version" in pmeta or "build_id" in pmeta or (waveslib and waveslib != baseline):
            if "version" in pmeta:
                info.find("Versions/PluginExternalVersion").text = str(pmeta["version"])
            ET.ElementTree(info).write(staged_contents / "Info.xml", encoding="utf-8", xml_declaration=True)
            mf_p = staged_contents / "manifest.yaml"
            mf_doc = yaml.load(mf_p.read_text(encoding="utf-8"), Loader=UniqueMap)
            ent, = mf_doc.values()
            if "version" in pmeta: ent["version"] = str(pmeta["version"])
            if "build_id" in pmeta: ent["BUILD_ID"] = int(pmeta["build_id"])
            if waveslib and "depends" in ent:
                lib = "WavesLib1_" + waveslib.replace(".", "_") + "_IID"
                host = "WaveShell1_WPAPI_2_" + waveslib.rpartition(".")[0].replace(".", "_") + "_IID"
                ent["depends"] = [lib if x.startswith("WavesLib1_") else host if x.startswith("WaveShell1_WPAPI_2_") else x
                                  for x in ent["depends"]]
            if "version" in pmeta or "build_id" in pmeta or "depends" in ent:
                mf_p.write_text(yaml.safe_dump(mf_doc, sort_keys=False), encoding="utf-8", newline="\n")

        m = parse_plugin_project(repo_dir, profile=profile, contents_override=staged_contents)
        bundle_tmp = tmp / m["cfg"]["bundle_name"]
        c = shutil.copytree(staged_contents, bundle_tmp / "Contents")
        _write_json(c / "Resources/openwsg_sync.json",
                    dict(schema=1, plugin_id=m["family"], plugin_name=m["name"],
                         version=m["version"], sdk_version=VERSION, **m["sync"]))
        _, sidecars = registration(c / "Resources")
        for rel_sc, sc_bytes in sidecars.items():
            dst = c / "Resources" / rel_sc
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(sc_bytes)
        win64_dir, lin64_dir = c / "Win64", c / "Linux64"
        win64_dir.mkdir(); lin64_dir.mkdir()

        shutil.copytree(SDK_ROOT / "runtime/control", tmp / "control_src")
        shutil.copyfile(SDK_ROOT / "runtime/win_stub.c", tmp / "win_stub.c")
        proc_stage = tmp / "processor"
        _write_parameter_ids(proc_stage, m)

        profile_inc, plugin_desc, block_checks, block_kernels = _emit_profile_and_desc(m)
        includes = dict(profile=profile_inc, plugin_desc=plugin_desc, registry=m["registry_inc"], tier2_assets=m["tier2_inc"])
        if m["tier2_assets"]:
            includes["sfwp_tier2_assets"] = m["sfwp_tier2_inc"]
        if m["mapping"]:
            mlines = [f"static constexpr unsigned char mapping{k}[]={{" + ",".join(map(str, (c / "Resources/PageTable" / f"{k}.xml").read_bytes())) + "};"
                      for k in m["mapping"]]
            mlines += ["switch(resource){", *(f"case {k}:return assign(mapping{k},sizeof(mapping{k}));" for k in m["mapping"]), "default:return SFWP_UNSUPPORTED;}"]
            includes["mapping"] = "\n".join(mlines) + "\n"
        if m["direct"]:
            _direct_headers(proc_stage, m)
        else:
            includes.update(block_checks=block_checks, block_kernels=block_kernels)
        for name, text in includes.items():
            _source(tmp / f"{name}.inc", text)
        elf_reports = _linux_images(m, tc, tmp, lin64_dir, strict_glibc)

        stub_lines = [
            f"WSG_PUBLIC WsgProcess {wfn};\nvoid {wfn}(WsgAudioBuffer *in, int32_t ni, int32_t n, WsgAudioBuffer *out, int32_t no, "
            f"int32_t *done, char *coef, char *state, WsgExternal *ext, WsgNativeShellInfo *shell) {{ (void)coef;(void)state;(void)ext;(void)shell; wsg_win_route_stub(in, ni, n, out, no, done); }}\n"
            for wfn in sorted(m["win_kernels"])
        ]
        _source(tmp / "win_stub_exports.inc", "".join(stub_lines))
        win_exe = tc["mingw_cc"].lower().endswith(".exe")
        win_sdk_inc = f"-I{_cc_path(SDK_ROOT / 'include', win_exe)}"
        stub_dll, main_dll = win64_dir / "GenericMultiCoreProcessor.dll", win64_dir / f"{m['name']}.dll"
        _run([tc["mingw_cc"], "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-DWSG_WINDOWS_V17",
              win_sdk_inc, "-I.", "-shared", "-static", "-s", *MINGW_PE_FLAGS,
              f"-Wl,--image-base,{_image_base(m['family'], 'processor')}",
              "win_stub.c", "-o", stub_dll.relative_to(tmp).as_posix()], tmp)
        asm_embed = ['.section .rdata,"dr"']
        for name in elf_reports:
            label, rel = f"sfwp_{name.lower()}", (lin64_dir / name).relative_to(tmp).as_posix()
            asm_embed += [".balign 16", f".globl {label}_start", f"{label}_start:", f'.incbin "{rel}"',
                          f".globl {label}_end", f"{label}_end:"]
        _source(tmp / "embed_elfs.S", "\n".join(asm_embed) + "\n")
        _run([tc["mingw_cc"], "-c", "embed_elfs.S", "-o", "embed_elfs.o"], tmp)

        ctrl_defs = ["-DSFWP_PROXY", "-DSFWP_RELEASE", "-DSFWP_STATIC_LIBSTDCXX", "-DSFWP_SERVER_ONLY",
                     f"-DSFWP_VIEW_CAPACITY={m['visible_capacity']}"]
        for cond, flag in ((m["direct"], "-DSFWP_DIRECT"), (m["block"], "-DSFWP_BLOCK_EFFECT"),
                           (m["capacity"] != 16, f"-DSFWP_PROJECT_CAPACITY={m['capacity']}"),
                           (bool(m["mapping"]), "-DSFWP_CONTROL_MAPPING"), (m["xlav"], "-DSFWP_HAS_XLAV")):
            if cond: ctrl_defs.append(flag)

        # Ordered read-only -I: SDK public headers and SDK control_src strictly precede generated .inc and plugin dirs.
        ctrl_inc = [win_sdk_inc, "-Icontrol_src", "-I.", "-Iprocessor", *_plugin_include_flags(m, win_exe)]
        ctrl_srcs = [f"control_src/{s}" for s in CONTROL_SOURCE_NAMES]
        _run([tc["mingw_cxx"], "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2", "-ffp-contract=off", "-fno-fast-math",
              *ctrl_defs, *ctrl_inc, "-static", "-s", *MINGW_PE_FLAGS,
              f"-Wl,--image-base,{_image_base(m['family'], 'control')}", "-shared", *ctrl_srcs, "embed_elfs.o",
              "-lxmllite", "-lshlwapi", "-o", main_dll.relative_to(tmp).as_posix()], tmp)
        blobs = {label: (lin64_dir / label).read_bytes() for label in elf_reports}
        embedded_shas = verify_control_dlls(win64_dir, m["name"], m["win_kernels"], m["dependency"], blobs)
        bundle_dst = build_dir / m["cfg"]["bundle_name"]
        shutil.move(str(bundle_tmp), str(bundle_dst))

    from .pack import generate_linux_fixtures
    fixtures = generate_linux_fixtures(m, bundle_dst, out_dir / "fixtures")
    _write_json(contract_dir / "contract.json", m["processor_contract"])
    common = {k: fixtures[k] for k in ("plugin_id", "build_profile", "contract_sha256",
                                       "processor_contract_sha256", "author_contract_sha256")}
    common.update(schema=3, architecture="openwsg-pure-server", name=m["name"], vendor=m["vendor"],
                  version=m["version"], publishable=m["publishable"], compatibility=compatibility(m["dependency"]))
    manifest_doc = {
        **common, "route_layout_sha256": m["route_layout_sha256"],
        "linux_elfs": elf_reports, "embedded_elfs": embedded_shas,
        "win64_stub_bytes": (bundle_dst / "Contents/Win64/GenericMultiCoreProcessor.dll").stat().st_size,
        "outputs": {p.relative_to(bundle_dst / "Contents").as_posix(): sha256_file(p)
                    for p in sorted((bundle_dst / "Contents").rglob("*")) if p.is_file()},
    }
    manifest_path = build_dir / "manifest.json"
    _write_json(manifest_path, manifest_doc)

    reg_sha = load_registry(registry_path)[1] if (registry_path and registry_path.is_file()) else None
    rec = {
        **common, "repository": m["cfg"]["repository"], "bundle_name": bundle_dst.name,
        "source_commit": git_head(repo_dir) or "unknown", "sdk_commit": git_head(SDK_ROOT) or "unknown",
        "bundle_sha256": fixtures["bundle_sha256"], "zip_sha256": None,
        "fixtures_sha256": fixtures["fixtures_sha256"], "registry_sha256": reg_sha,
        "xlmc_sha256": elf_reports["XLMC"]["sha256"], "xlav_sha256": elf_reports.get("XLAV", {}).get("sha256"),
        "model_sha256": m["model_hashes"], "sdk_manifest_sha256": sha256_file(manifest_path),
        "physical": False, "stage_qualified": False,
    }
    _write_json(out_dir / "build_record.json", rec)
    if pack_zip:
        from .pack import pack_plugin_release
        return pack_plugin_release(repo_dir=repo_dir, release_dir=out_dir, registry_path=registry_path,
                                   ledger_path=ledger_path, verify_negatives=verify_negatives)
    return rec
