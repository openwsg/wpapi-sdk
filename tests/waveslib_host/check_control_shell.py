#!/usr/bin/env python3
"""Windows LV1 Control-Plane Host Verifier (`tests/waveslib_host/check_control_shell.py`).

Pure SoundGrid Server Law 3:
  Windows NEVER runs audio DSP replay, callback timing, or model inference.
  Verifies on Windows:
    1. PE32+ static audit (`105` `ordinary_wp.csv` exports, 15-line stub size & exports,
       zero `AVXProcessor.dll`, static C++ runtime, `.incbin` embedded `XLMC`/`XLAV` parity).
    2. Real Windows NT kernel PE loader mapping (`LoadLibraryExW`) of both `Win64/<Plugin>.dll`
       and `Win64/GenericMultiCoreProcessor.dll`.
    3. When `WavesLib1` is installed locally, resolves every route via `CProcessCodeManager`
       and verifies `States` & `Coefs` wire words against `ProcessXML`.

Zero `assert` statements (safe under `python -O -B`).
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
from typing import Any
import zipfile

SDK_ROOT = Path(__file__).resolve().parents[2]
if str(SDK_ROOT) not in sys.path:
    sys.path.insert(0, str(SDK_ROOT))

from wsg_sdk.build import WIN_STUB_MAX_BYTES, inspect_pe, verify_embedded_elfs
from wsg_sdk.model import extract_bundle_contract, sha256_file, waveslib_profile
from wsg_sdk.resources import require

P, I, U, Q, B, S = C.c_void_p, C.c_int32, C.c_uint32, C.c_uint64, C.c_bool, C.c_char_p


class Wp17Api3Call(C.Structure):
    _fields_ = [
        ("version", U), ("status", I), ("instance", P), ("request", S),
        ("reply", P), ("replyCapacity", I), ("reserved", U), ("binary", P),
        ("binaryBytes", I), ("reserved2", U), ("extra", P),
    ]

require((C.sizeof(Wp17Api3Call), Wp17Api3Call.binary.offset, Wp17Api3Call.extra.offset) == (64, 40, 56), "API3 layout")


def _fourcc(s: str) -> int:
    return int.from_bytes(s.encode("ascii"), "big")


def _waves_dll(version: str) -> Path:
    env = os.environ.get("OPENWSG_WAVES_PLUGINS_DIR", "").strip()
    prof = waveslib_profile(version)
    root = Path(env) if env else Path(r"C:\Program Files (x86)\Waves") / ("Plug-Ins V" + version.split(".")[0])
    return root / f"WavesLib1_{version}.framework/Versions/A" / prof["dll_name"]


class WavesControlHost:
    def __init__(self, dep_version: str) -> None:
        prof = waveslib_profile(dep_version)
        dll_p = _waves_dll(dep_version)
        require(dll_p.is_file(), f"WavesLib1 binary not found: {dll_p}")
        require(sha256_file(dll_p) == prof["sha256"], f"WavesLib1 SHA-256 mismatch at {dll_p}")
        self.tag = prof["cpp_ns_tag"]
        self.lib = C.WinDLL(str(dll_p.resolve()), winmode=0x800)

    def fn(self, sym: str, restype: Any, *argtypes: Any) -> Any:
        f = self.lib[sym.replace("@$@@", "@" + self.tag + "@@")]
        f.restype = restype
        f.argtypes = argtypes
        return f

    @contextmanager
    def obj(self, typ: str, ctor: str = "QEAA@XZ", dtor: str = "QEAA@XZ", args: tuple[Any, ...] = (), vals: tuple[Any, ...] = (), words: int = 512):
        create = self.fn(f"??0{typ}@@{ctor}", P, P, *args)
        delete = self.fn(f"??1{typ}@@{dtor}", None, P)
        buf = (Q * words)()
        require(create(buf, *vals) == C.addressof(buf), f"Constructor failed: {typ}")
        try:
            yield buf
        finally:
            delete(buf)


def verify_control_shell(candidate: Path, *, require_waveslib: bool = False) -> dict[str, Any]:
    require(sys.platform == "win32", "Windows control-shell check runs on Windows x64 only")
    candidate = Path(candidate).resolve(strict=True)
    k32 = C.WinDLL("kernel32", use_last_error=True)
    k32.LoadLibraryExW.argtypes = [C.c_wchar_p, C.c_void_p, C.c_uint32]
    k32.LoadLibraryExW.restype = C.c_void_p
    k32.FreeLibrary.argtypes = [C.c_void_p]

    with tempfile.TemporaryDirectory(prefix="wsg-winhost-", ignore_cleanup_errors=True) as td:
        stage = Path(td)
        if candidate.is_file() and candidate.suffix.lower() == ".zip":
            with zipfile.ZipFile(candidate, "r") as zf:
                zf.extractall(stage)
            bundles = [p for p in stage.iterdir() if p.is_dir() and p.name.endswith(".bundle")]
            require(len(bundles) == 1, "Expected 1 .bundle in release ZIP")
            bundle_dir = bundles[0]
            fx_dir = stage / "fixtures"
        else:
            bundle_dir = candidate
            fx_dir = candidate.parent / "fixtures"

        contract = extract_bundle_contract(bundle_dir)
        w64 = bundle_dir / "Contents/Win64"
        l64 = bundle_dir / "Contents/Linux64"
        require(not (w64 / "AVXProcessor.dll").exists(), "Abolished Win64/AVXProcessor.dll present")
        stub_dll = w64 / "GenericMultiCoreProcessor.dll"
        ctrl_dll = w64 / f"{contract['name']}.dll"
        require(stub_dll.is_file() and stub_dll.stat().st_size <= WIN_STUB_MAX_BYTES, "Invalid Win64 route stub")
        require(ctrl_dll.is_file(), f"Missing Win64 control shell: {ctrl_dll}")

        for dll in (stub_dll, ctrl_dll):
            handle = k32.LoadLibraryExW(str(dll), None, 0x1)
            require(bool(handle), f"Windows NT LoadLibraryExW failed on {dll.name} (err={C.get_last_error()})")
            k32.FreeLibrary(handle)

        win_entries = {r["entry"] for r in contract["routes"] if r["os"] == "Win"}
        s_exp, s_imp = inspect_pe(stub_dll)
        require(s_exp == win_entries and not any(i.lower().startswith("libstdc++") for i in s_imp), "Win64 stub PE check failed")
        _, m_imp = inspect_pe(ctrl_dll, waveslib=contract["waveslib"])
        require(not any(i.lower().startswith("libstdc++") for i in m_imp), "Win64 control PE check failed")
        blobs = {p.name: p.read_bytes() for p in (l64 / "XLMC", l64 / "XLAV") if p.is_file()}
        embedded = verify_embedded_elfs(ctrl_dll, blobs)

        dep_ver = contract["waveslib"]
        dll_p = _waves_dll(dep_ver)
        checked_routes: list[str] = []
        api3_verified = False
        waveslib_loaded = False
        if require_waveslib or dll_p.is_file():
            require(bool(win_entries), "No Win64 routes to verify")
            host = WavesControlHost(dep_ver)
            waveslib_loaded = True
            ctrl_lib = C.WinDLL(str(ctrl_dll), winmode=0x800)
            wp_create = ctrl_lib.WP_CreateInstance
            wp_create.argtypes, wp_create.restype = [P], I
            wp_init = ctrl_lib.WP_InitInstanceData
            wp_init.argtypes, wp_init.restype = [P], I
            wp_idle = ctrl_lib.WP_DoIdleAlg
            wp_idle.argtypes, wp_idle.restype = [P], I
            wp_api3 = ctrl_lib.WP_PluginAPI3
            wp_api3.argtypes, wp_api3.restype = [C.POINTER(Wp17Api3Call)], I
            wp_get_chunk = ctrl_lib.WP_GetChunk
            wp_get_chunk.argtypes, wp_get_chunk.restype = [P, U, P, B], I
            wp_set_chunk = ctrl_lib.WP_SetChunk
            wp_set_chunk.argtypes, wp_set_chunk.restype = [P, U, P], I
            wp_set_val = ctrl_lib.WP_SetControllerValue
            wp_set_val.argtypes, wp_set_val.restype = [P, I, C.c_double], I
            wp_delete = ctrl_lib.WP_DeleteInstance
            wp_delete.argtypes, wp_delete.restype = [P], I
            mem_ptr = host.fn("?GetPtr@WCStConstMemObj@Utils@$@@QEBAPEAXXZ", P, P)
            mem_len = host.fn("?GetPtrSize@WCStConstMemObj@Utils@$@@QEBA_KXZ", Q, P)
            mem_assign = host.fn("?Assign@WCStMemObj@Utils@$@@QEAAHPEBD_K@Z", I, P, S, Q)
            folder_utf8 = str(bundle_dir.resolve()).encode("utf-8")
            read_fn = host.fn("?ReadProcCodeDescForComponent@CProcessCodeManager@$@@QEAAHAEAUWavesComponentInfo@2@AEAVWCResContainerUser@RM@2@@Z", I, P, P, P)
            sel_fn = host.fn("?FindWeakestProcessor@CProcessCodeManager@$@@QEAA_NAEAUSProcessorSpec@2@@Z", B, P, P)
            req_fn = host.fn("?GetDSPReqResForSpecificProcessor@CProcessCodeManager@$@@QEAA_NAEBUSProcessorSpec@2@AEAUSDSPReqRes@ProcessMemory@2@@Z", B, P, P, P)

            with host.obj("WCStPath@FM@$", "QEAA@PEBD_N@Z", "UEAA@XZ", (S, B), (folder_utf8, False)) as wpath, \
                 host.obj("WCStResContainer@RM@$", "QEAA@AEBVWCStPath@FM@2@HI@Z", "UEAA@XZ", (P, I, U), (wpath, 0, 0)) as res_c:
                res_user = C.byref(res_c, 16)
                for rt in [r for r in contract["routes"] if r["os"] == "Win"]:
                    with host.obj("WavesComponentInfo@$") as cinfo, \
                         host.obj("CProcessCodeManager@$", dtor="UEAA@XZ") as mgr, \
                         host.obj("SDSPReqRes@ProcessMemory@$") as req:
                        (U * 2).from_buffer(cinfo, 32)[:] = [_fourcc(rt["kind"]), _fourcc(rt["component"])]
                        rc = read_fn(mgr, cinfo, res_user)
                        proc_spec = (U * 2)()
                        require(rc == 0 and bool(sel_fn(mgr, proc_spec)) and bool(req_fn(mgr, proc_spec, req)),
                                f"Route table load failed for {rt['component']}/{rt['kind']}")
                        flds = (I * 22).from_buffer(req)
                        require(flds[2] == rt["states"] and flds[3] == rt["coefs"],
                                f"States/Coefs mismatch in WavesLib1 for {rt['component']}/{rt['kind']}")
                        # Live control-instance + WP_PluginAPI3 JSON-RPC mutation & meter roundtrip
                        require(wp_create(cinfo) == 0, f"WP_CreateInstance failed for {rt['component']}/{rt['kind']}")
                        try:
                            require(wp_init(cinfo) == 0, f"WP_InitInstanceData failed for {rt['component']}/{rt['kind']}")
                            require(wp_idle(cinfo) == 0, f"WP_DoIdleAlg failed for {rt['component']}/{rt['kind']}")
                            require(wp_set_val(cinfo, 0, C.c_double(500.0)) == 0, "Offline WP_SetControllerValue failed")
                            xpst_tag = _fourcc("XPst")
                            with host.obj("WCStMemObj@Utils@$") as mem:
                                require(wp_get_chunk(cinfo, xpst_tag, mem, True) == 0, "WP_GetChunk(XPst) failed")
                                xml = C.string_at(mem_ptr(mem), mem_len(mem))
                                require(b"<OpenWSGParameterSchema>" in xml and wp_set_chunk(cinfo, xpst_tag, mem) == 0,
                                        "WP_SetChunk(XPst) roundtrip failed")
                                s_open = b"<OpenWSGParameterSchema>"
                                pos = xml.find(s_open) + len(s_open)
                                bad_digit = b"b" if xml[pos:pos + 1] == b"a" else b"a"
                                stale_xml = xml[:pos] + bad_digit * 64 + xml[pos + 64:]
                                require(mem_assign(mem, stale_xml, len(stale_xml)) == 0, "WCStMemObj::Assign failed")
                                require(wp_set_chunk(cinfo, xpst_tag, mem) == -4,
                                        "Outdated XPst parameter schema was not rejected with SF_FORMAT (-4)")
                            for offset, req_obj in enumerate((
                                {"jsonrpc": "2.0", "id": 1, "method": "SetBypass", "params": {"bypass": True}},
                                {"jsonrpc": "2.0", "id": 2, "method": "SetMute", "params": {"mute": False}},
                                {"jsonrpc": "2.0", "id": 3, "method": "SetActiveSetupType", "params": {"active_setup": "setB"}},
                                {"jsonrpc": "2.0", "id": 4, "method": "SetActiveSetupType", "params": {"active_setup": "setA"}},
                                {"jsonrpc": "2.0", "id": 5, "method": "MetersGetValue", "params": {"meter_id": 0}},
                                {"jsonrpc": "2.0", "id": 6, "method": "MetersResetClip", "params": {"meter_id": 0}},
                            )):
                                raw_req = json.dumps(req_obj).encode("utf-8")
                                rep_buf = C.create_string_buffer(1024)
                                call = Wp17Api3Call(1, -1, C.addressof(cinfo), raw_req, C.addressof(rep_buf), 1023)
                                wire = C.create_string_buffer(C.sizeof(call) + offset)
                                C.memmove(C.byref(wire, offset), C.byref(call), C.sizeof(call))
                                rc = wp_api3(C.cast(C.byref(wire, offset), C.POINTER(Wp17Api3Call)))
                                require(rc == 0 and Wp17Api3Call.from_buffer_copy(wire, offset).status == 0,
                                        f"WP_PluginAPI3 {req_obj['method']} failed on {rt['component']}/{rt['kind']}: {rep_buf.value!r}")
                                rep_doc = json.loads(rep_buf.value.decode("utf-8"))
                                require("result" in rep_doc and "error" not in rep_doc,
                                        f"WP_PluginAPI3 {req_obj['method']} returned error: {rep_doc}")
                            api3_verified = True
                        finally:
                            require(wp_delete(cinfo) == 0, f"WP_DeleteInstance failed for {rt['component']}/{rt['kind']}")
                        checked_routes.append(f"{rt['component']}/{rt['kind']}")
            k32.FreeLibrary(ctrl_lib._handle)
            del ctrl_lib

        return {
            "status": "passed",
            "plugin_id": contract["plugin_id"],
            "waveslib": dep_ver,
            "waveslib_path": str(dll_p.resolve()) if waveslib_loaded else None,
            "waveslib_sha256": waveslib_profile(dep_ver)["sha256"] if waveslib_loaded else None,
            "waveslib_host_loaded": waveslib_loaded,
            "api3_rpc_verified": api3_verified,
            "routes_verified": checked_routes,
            "win64_stub_bytes": stub_dll.stat().st_size,
            "embedded_elfs": embedded,
            "fixtures_present": fx_dir.is_dir(),
        }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("candidate", type=Path, help="Path to .bundle or -release.zip")
    ap.add_argument("--require-waveslib", action="store_true", help="Fail unless the selected local WavesLib1 DLL can run the route and API3 checks")
    args = ap.parse_args(argv)
    sys.stdout.write(json.dumps(verify_control_shell(args.candidate, require_waveslib=args.require_waveslib), indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
