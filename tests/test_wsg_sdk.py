#!/usr/bin/env python3
"""Comprehensive Linux `-O -B` Self-Test Suite for OpenWSG Pure Server SDK (`wsg_sdk`).

Executes exclusively on Linux (native `gcc/g++` + MinGW cross-compiler, zero `wsl.exe`, zero `assert`):
  1. Native C11/C++20 RT & async contracts (`valid_probe.c`, `fixed_latency_ref.c`,
     `wsg_meter.h`, `sfwp/mini_json.hpp`).
  2. Single-host Linux + MinGW build, deterministic release pack (twice -> identical `zip_sha256`),
     and full 6-gate `admit` (including 26-hook `LD_PRELOAD` + 48/96 kHz `fmt=1/4` + `EAGAIN`)
     on `ref_direct`, `ref_block` and `ref_stream_offload`.
  3. Mandatory negative counterexamples:
     - `rt_preload.c` catches direct `malloc`, `pthread_mutex_lock`, and blocking `open`/`read`;
     - `hygiene` rejects `#ifdef _WIN32` in plugin DSP sources and Python `assert` statements;
     - `admit` rejects embedded `.cpp/.h` in ZIP, `Win64/AVXProcessor.dll` in ZIP, bloated non-stub
       `Win64/GenericMultiCoreProcessor.dll`, cleared `source_commit`, swapped ZIP, and swapped `.bin` fixture;
     - `sdk_lock.json` rejects `HEAD != sdk_commit`, short SHAs, and legacy keys.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import unittest
import zipfile

SDK_ROOT = Path(__file__).resolve().parents[1]
if str(SDK_ROOT) not in sys.path:
    sys.path.insert(0, str(SDK_ROOT))

from wsg_sdk.admit import validate_rt_evidence, verify_candidate
from wsg_sdk.build import WIN_STUB_MAX_BYTES, build_plugin, inspect_pe
from wsg_sdk.hygiene import run_hygiene_checks
from wsg_sdk.model import check_ledger_immutability, git_head, load_registry, load_sdk_lock, parse_plugin_project, verify_sdk_lock
from wsg_sdk.pack import pack_plugin_release, write_deterministic_zip
from wsg_sdk.resources import DEFAULT_RESOURCES


def _run(cmd: list[str], cwd: Path, env: dict[str, str] | None = None) -> sp.CompletedProcess[str]:
    res = sp.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=180)
    if res.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={res.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2000:]}\nSTDERR:\n{res.stderr[-2000:]}"
        )
    return res


class TestPureServerWsgSdk(unittest.TestCase):
    def test_01_sdk_repo_hygiene(self) -> None:
        rep = run_hygiene_checks(SDK_ROOT, tracked_only=False)
        self.assertEqual(rep["status"], "passed", json.dumps(rep, indent=2))
        py_lines = sum(
            len(p.read_text(encoding="utf-8").splitlines())
            for p in (SDK_ROOT / "wsg_sdk").glob("*.py")
        )
        self.assertLessEqual(py_lines, 2980, f"wsg_sdk line budget exceeded: {py_lines} > 2980")

    def test_malformed_metadata_reports_all_gates(self):
        with tempfile.TemporaryDirectory() as td:
            archive = Path(td) / "candidate.zip"
            write_deterministic_zip(archive, [
                ("build_record.json", b'{"publishable":false,"publishable":true}'),
                ("contract/contract.json", b'{"compute":'),
                ("fixtures/fixtures_manifest.json", b'[]'),
            ])
            report = verify_candidate(archive)
            self.assertFalse(report["admitted"])
            checks = {row["id"]: row for row in report["checks"]}
            self.assertEqual(len(checks), 6)
            self.assertIn("build_record.json: Duplicate JSON key", checks["build_provenance_binding"]["summary"])
            issues = checks["contract_and_fixture_binding"]["summary"]
            self.assertIn("fixtures_manifest.json: expected a JSON object", issues)
            self.assertIn("contract.json:", issues)
            self.assertEqual(checks["linux_rt_preload_and_tempo_replay"]["status"], "blocked")

    def test_malformed_packet_and_ledger_rows_report_both_gates(self):
        project = SDK_ROOT / "tests/ref_plugins/ref_direct"
        model = parse_plugin_project(project)
        entries = [(f"{model['name']}.bundle/{p.relative_to(project).as_posix()}", p)
                   for p in (project / "Contents").rglob("*") if p.is_file()]
        entries.append(("contract/contract.json", json.dumps(model["processor_contract"]).encode()))
        entries.append(("fixtures/sample.bin", bytes(4 * model["routes"][0]["Coefs"])))
        with tempfile.TemporaryDirectory() as td:
            archive, ledger = Path(td) / "candidate.zip", Path(td) / "releases.json"
            for files, malformed, expected in (
                (None, b'{"releases":', "files must be a non-empty object"),
                ([], b'{"releases":null}', "files must be a non-empty object"),
                ({"sample.bin": None}, b'{"releases":[null]}', "sample.bin: invalid fixture metadata"),
                ({"sample.bin": {"bytes": "bad"}}, b'{"releases":[],"releases":[]}', "sample.bin: invalid fixture metadata"),
                ({"sample.bin": {"bytes": []}}, b'{"releases":[{"plugin_id":"TEST","version":[1]}]}', "invalid fixture metadata"),
            ):
                with self.subTest(files=files):
                    ledger.write_bytes(malformed)
                    manifest = json.dumps({"files": files}).encode()
                    write_deterministic_zip(archive, [*entries, ("fixtures/fixtures_manifest.json", manifest)])
                    report = verify_candidate(archive, ledger_path=ledger)
                    checks = {row["id"]: row for row in report["checks"]}
                    self.assertEqual(len(checks), 6)
                    self.assertIn("Invalid release ledger", checks["registry_and_ledger_policy"]["summary"])
                    self.assertIn(expected, checks["contract_and_fixture_binding"]["summary"])
                    self.assertEqual(checks["linux_rt_preload_and_tempo_replay"]["status"], "blocked")

    def test_ledger_keeps_version_binding_in_both_formats(self):
        row = dict(plugin_id="TEST", version="1.0", zip_sha256="a" * 64)
        with tempfile.TemporaryDirectory() as td:
            ledger = Path(td) / "releases.json"
            for doc in ({"schema": 1, "releases": [row]}, {"TEST": {"1.0": row["zip_sha256"]}}):
                ledger.write_bytes(json.dumps(doc).encode())
                self.assertTrue(check_ledger_immutability(ledger, "TEST", "1.0", "a" * 64)[0])
                self.assertFalse(check_ledger_immutability(ledger, "TEST", "1.0", "b" * 64)[0])

    def test_dsp_hygiene_covers_implicit_headers_and_compiled_sources(self):
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            (repo / "plugin.yaml").write_bytes(b"dsp: {include_dirs: [src], sources: [./unit.cxx, direct.C]}\n")
            (repo / "src").mkdir()
            paths = ["layout.h", "src/inline.inl", "unit.cxx", "direct.C"]
            for name in [*paths, "control.cpp"]:
                (repo / name).write_bytes(b"#ifdef _WIN32\n#endif\n")
            report = run_hygiene_checks(repo)
            check = next(c for c in report["checks"] if c["id"] == "pure_linux_dsp_no_win32_ifdef")
            self.assertCountEqual(check["findings"], paths)

    def test_git_index_hygiene(self):
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            _run(["git", "init"], repo)
            _run(["git", "config", "core.autocrlf", "false"], repo)
            for name in ("DLL\u5b89\u88c5.md", "code.rs", "Cargo.toml"):
                (repo / name).write_bytes(b"line\n")
            _run(["git", "add", "."], repo)
            for path in repo.glob("*.*"):
                if path.is_file():
                    path.write_bytes(b"line\r\n")
            clean = run_hygiene_checks(repo, tracked_only=True)
            self.assertEqual((clean["status"], clean["scanned_files"]), ("passed", 3))
            _run(["git", "add", "."], repo)
            bad = run_hygiene_checks(repo, tracked_only=True)
            self.assertEqual(sum(len(c["findings"]) for c in bad["checks"]), 3)

    def test_02_native_c11_cpp20_rt_and_async_suites(self) -> None:
        lrt = SDK_ROOT / "tests/linux_rt"
        inc = f"-I{SDK_ROOT / 'include'}"
        with tempfile.TemporaryDirectory(prefix="wsg-lrt-") as td:
            work = Path(td)

            # 1. Exact valid.c waveform [8,16) + model bump + revoke probe (C11 & C++20)
            for label, cc, std, extra in (("c11", "gcc", "c11", []), ("cpp20", "g++", "c++20", ["-x", "c++"])):
                exe = work / f"valid_{label}"
                _run([cc, f"-std={std}", "-O2", "-Wall", "-Wextra", "-Werror", inc, *extra,
                      str(lrt / "valid_probe.c"), "-o", str(exe)], work)
                out = _run([str(exe)], work).stdout.strip()
                self.assertIn("valid at s=8: 1, s=16: 0, after model bump+revoke: 0", out)

            # 2. fixed_latency_ref.c (Mode B D=192 & D=0 + Mode A coeff expiry via sf_async_compute_valid)
            ref_exe = work / "fixed_latency_ref"
            _run([
                "gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-DSF_WRAP_ALLOC_PROOF", inc,
                str(lrt / "fixed_latency_ref.c"),
                "-fno-builtin-malloc", "-fno-builtin-calloc", "-fno-builtin-realloc", "-fno-builtin-free",
                "-Wl,--wrap=malloc", "-Wl,--wrap=calloc", "-Wl,--wrap=realloc", "-Wl,--wrap=free",
                "-lm", "-o", str(ref_exe),
            ], work)
            import struct
            x_in = [((2 * ((i * 2654435761) & 0xFFFF) + 1) - 65536) / 65536.0 for i in range(1024)]
            (work / "in.f32").write_bytes(struct.pack(f"<{len(x_in)}f", *x_in))
            (work / "sched.txt").write_text("8 0 0 0\n" * 128, encoding="ascii")
            meta = json.loads(_run([
                str(ref_exe), "--in", "in.f32", "--out", "out.f32", "--schedule", "sched.txt",
                "--delay", "192", "--channels", "1", "--side", "0", "--mode", "waveform", "--wet-gain", "-1.0",
            ], work).stdout)
            self.assertEqual(meta["rt_allocs"], 0)
            self.assertEqual(meta["rt_frees"], 0)
            self.assertEqual(meta["wet_samples"], 1024 - 192)
            y_out = list(struct.unpack("<1024f", (work / "out.f32").read_bytes()))
            self.assertTrue(all(y_out[i] == 0.0 for i in range(192)))
            self.assertTrue(all(y_out[i] == -x_in[i - 192] for i in range(192, 1024)))

            # 3. wsg_meter.h bypass-flag packing roundtrip + sfwp/mini_json.hpp C++17 suite
            m_src = work / "meter_byp.c"
            m_src.write_text(
                '#include "native/wsg_meter.h"\n'
                'int main(void) {\n'
                '    uint32_t f = wsg_telemetry_pack_bypass_flags(WSG_TELEM_FLAG_PEAK, 2u, 37u);\n'
                '    if (!wsg_telemetry_has_bypass_state(f)) return 1;\n'
                '    if (wsg_telemetry_unpack_bypass_reason(f) != 2u) return 2;\n'
                '    if (wsg_telemetry_unpack_auto_bypass_blocks(f) != 37u) return 3;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            _run(["gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", inc, str(m_src), "-o", str(work / "mb")], work)
            _run([str(work / "mb")], work)

            for src in (lrt / "mini_json_test.cpp", lrt / "cue_link_test.cpp", lrt.parent / "test_control_quality.cpp"):
                exe = work / src.stem
                _run(["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", inc,
                      str(src), "-o", str(exe)], work)
                self.assertIn(f"PASS: {src.stem}", _run([str(exe)], work).stdout)

    def test_03_single_host_build_pack_determinism_and_admit_positive_and_negative(self) -> None:
        # Use a staging dir under SDK_ROOT / "build" so local WSL + MinGW cross-compiler sees relative paths cleanly
        tmp_base = SDK_ROOT / "build"
        tmp_base.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tmp_base, prefix="test-sdk-") as td:
            work = Path(td)
            reg_path = work / "registry.json"
            led_path = work / "releases.json"
            reg_path.write_text(json.dumps({
                "schema": 1,
                "plugins": [
                    {
                        "repository": "openwsg/wpapi-sdk",
                        "family": "SNGN",
                        "bundle": "OpenWSG Native Gain.bundle",
                        "guid": "f9422f27-b528-497a-835c-3255c9def9c9",
                        "components": {"Nx1A": "ProcessLevel", "B2xR": "ProcessLevel"},
                        "capabilities": {"topology": "sample_block", "fault_policy": "bypass_dry"},
                    },
                    {
                        "repository": "openwsg/wpapi-sdk",
                        "family": "SFFL",
                        "bundle": "OpenWSG Mini Filter.bundle",
                        "guid": "805b3b0d-6f40-4300-a84c-293ae5b6ead4",
                        "components": {"SFLM": "RunSFFL1", "SFLS": "RunSFFL2"},
                        "capabilities": {"topology": "sample_block", "fault_policy": "bypass_dry", "stateful": True},
                    },
                    {
                        "repository": "openwsg/wpapi-sdk",
                        "family": "RFS0",
                        "bundle": "StreamOffload.bundle",
                        "guid": "ac42fcc7-ddb2-46ea-91f9-524653300001",
                        "components": {"RFM0": "RunRFS0", "RFS1": "RunRFS0"},
                        "capabilities": {"topology": "waveform_stream", "fault_policy": "bypass_dry",
                                         "stateful": True, "async_compute": True},
                    },
                ],
                "retired": [],
            }, indent=2) + "\n", encoding="utf-8")
            led_path.write_text(json.dumps({"schema": 1, "releases": []}, indent=2) + "\n", encoding="utf-8")

            for fx_name, fam_id in (("ref_direct", "SNGN"), ("ref_block", "SFFL"), ("ref_stream_offload", "RFS0")):
                proj = work / fx_name
                shutil.copytree(SDK_ROOT / "tests/ref_plugins" / fx_name, proj)

                if fx_name == "ref_direct":
                    with (proj / "plugin.yaml").open("a") as config:
                        config.write("compute: {topology: sample_block, backends: [host_cpu_direct], fault_policy: bypass_dry}\n")
                if fx_name == "ref_block":
                    with (proj / "plugin.yaml").open("a", encoding="utf-8") as config:
                        config.write('sync:\n  local_monitor_params: ["PARAM_OUT", "PARAM_*Q"]\n  trigger_params: ["PARAM_MODE"]\n')

                # Init temp git repo so sealed source_commit is a real 40-hex commit
                _run(["git", "init", "-b", "main"], proj)
                _run(["git", "config", "user.email", "ci@openwsg.local"], proj)
                _run(["git", "config", "user.name", "OpenWSG CI"], proj)
                _run(["git", "add", "-A"], proj)
                _run(["git", "commit", "-m", "init fixture"], proj)

                out1 = work / f"{fx_name}_out1"
                rec1 = build_plugin(proj, out1, profile="release", registry_path=reg_path, ledger_path=led_path, strict_glibc=(2, 14),
                                    pack_zip=True, verify_negatives=True)
                zip1 = Path(rec1["zip_path"])
                prov1 = Path(rec1["provenance_path"])

                sync_path = f"{rec1['bundle_name']}/Contents/Resources/openwsg_sync.json"
                with zipfile.ZipFile(zip1) as zf:
                    sync = zf.read(sync_path)
                self.assertEqual(sync, (out1 / "build" / sync_path).read_bytes())
                self.assertTrue(sync.endswith(b"\n"))
                self.assertNotIn(b"\r", sync)
                self.assertEqual(json.loads(sync), dict(
                    schema=1, plugin_id=fam_id, plugin_name=rec1["name"], version=rec1["version"], sdk_version="1.0.0",
                    local_monitor_params=[0, 1, 4] if fx_name == "ref_block" else [],
                    trigger_params=[2] if fx_name == "ref_block" else [],
                ))

                # Pack a second time and verify identical zip_sha256!
                rec2 = pack_plugin_release(repo_dir=proj, release_dir=out1, registry_path=reg_path, ledger_path=led_path)
                self.assertEqual(rec1["zip_sha256"], rec2["zip_sha256"])

                # Full six-gate admission, with real ELF calls under both preload libraries.
                rep = verify_candidate(zip1, provenance_path=prov1, registry_path=reg_path,
                                       ledger_path=led_path, require_ledger=True, strict_glibc=(2, 14))
                self.assertTrue(rep["admitted"], [c["summary"] for c in rep["checks"] if c["status"] != "passed"])
                self.assertEqual(rep["qualification_stage"], "release_verified")
                self.check_bench(out1 / "build" / rec1["bundle_name"], zip1, rep, fx_name, rec1["negative_checks"])

                if fx_name == "ref_direct":
                    # Source directory must stay clean (none of the 4 synthesized defaults written into source).
                    for rel_def in DEFAULT_RESOURCES:
                        self.assertFalse((proj / "Contents/Resources" / rel_def).exists())
                    self.assertEqual(_run(["git", "status", "--porcelain"], proj).stdout.strip(), "")
                    # Explicitly committing the 4 canonical default files must produce an identical admitted bundle.
                    proj_explicit = work / "ref_direct_explicit"
                    shutil.copytree(proj, proj_explicit)
                    for rel_def, data in DEFAULT_RESOURCES.items():
                        dst = proj_explicit / "Contents/Resources" / rel_def
                        dst.parent.mkdir(parents=True, exist_ok=True)
                        dst.write_bytes(data)
                    _run(["git", "add", "-A"], proj_explicit)
                    _run(["git", "commit", "-m", "add canonical default resources"], proj_explicit)
                    out_exp = work / "ref_direct_explicit_out"
                    rec_exp = build_plugin(proj_explicit, out_exp, profile="release", registry_path=reg_path,
                                           ledger_path=led_path, strict_glibc=(2, 14), pack_zip=True)
                    self.assertEqual(rec_exp["bundle_sha256"], rec1["bundle_sha256"])
                    self.assertEqual(rec_exp["contract_sha256"], rec1["contract_sha256"])
                    # Custom override on one of the 4 default files must be honored in the built bundle.
                    custom_dae = DEFAULT_RESOURCES["DAEFlags/1000.xml"].replace(
                        b"ePlugInCategory_Effect", b"ePlugInCategory_Dynamics"
                    )
                    (proj_explicit / "Contents/Resources/DAEFlags/1000.xml").write_bytes(custom_dae)
                    _run(["git", "add", "-A"], proj_explicit)
                    _run(["git", "commit", "-m", "custom DAEFlags override"], proj_explicit)
                    out_ov = work / "ref_direct_override_out"
                    rec_ov = build_plugin(proj_explicit, out_ov, profile="release", registry_path=reg_path,
                                          ledger_path=led_path, strict_glibc=(2, 14))
                    ov_bundle = out_ov / "build" / rec_ov["bundle_name"]
                    self.assertEqual((ov_bundle / "Contents/Resources/DAEFlags/1000.xml").read_bytes(), custom_dae)
                    self.assertNotEqual(rec_ov["bundle_sha256"], rec1["bundle_sha256"])

                if fx_name == "ref_direct":
                    for opts in (dict(run_rt_replay=False), dict(cycle_limits={"max_96000": 135001})):
                        diag = verify_candidate(zip1, provenance_path=prov1, registry_path=reg_path, **opts)
                        self.assertEqual((diag["admitted"], diag["qualification_stage"]), (False, "diagnostic_only"))
                    for mutation in (lambda ev: ev["images"].pop("XLAV_eagain"),
                                     lambda ev: ev["images"]["XLMC_rt_audit"]["routes"].pop(),
                                     lambda ev: ev["images"]["XLMC_eagain"].pop("errors"),
                                     lambda ev: ev["cycle_limits"].update(p99=36001),
                                     lambda ev: ev["images"]["XLAV_rt_audit"]["totals"].update(malloc=1)):
                        copy = json.loads(json.dumps(rep))
                        mutation(copy["checks"][-1]["evidence"])
                        with self.assertRaises(ValueError):
                            validate_rt_evidence(copy)
                    dll = out1 / "build" / rec1["bundle_name"] / "Contents/Win64" / (rec1["name"] + ".dll")
                    damaged = work / "binding.dll"
                    damaged.write_bytes(dll.read_bytes().replace(b"OPENWSG_WAVESLIB_BIND=", b"OPENWSG_WAVESLIB_FAIL="))
                    with self.assertRaisesRegex(ValueError, "binding mismatch"):
                        inspect_pe(damaged, waveslib="17.1.42")

                # Negative A: AVXProcessor.dll inside ZIP must be rejected
                avx_zip = work / f"{fx_name}_bad_avx.zip"
                with zipfile.ZipFile(zip1, "r") as zin:
                    ents = [(n, zin.read(n)) for n in sorted(zin.namelist())]
                bname = next(n.split("/")[0] for n, _ in ents if ".bundle/" in n)
                self.assertFalse(any(".bundle/Contents/" in n and "replay" in n for n, _ in ents))
                manifest = json.loads(dict(ents)["fixtures/fixtures_manifest.json"])
                self.assertIn("0", manifest["replay_packets"])
                manifest["replay_packets"]["0"]["default"] = manifest["replay_packets"]["48000"]["default"]
                tampered = work / "tampered.zip"
                fake_sha = write_deterministic_zip(tampered, [(n, json.dumps(manifest).encode() if n ==
                    "fixtures/fixtures_manifest.json" else data) for n, data in ents])
                fake_prov = work / "tampered.json"
                fake_prov.write_text(json.dumps({**json.loads(prov1.read_text()), "zip_sha256": fake_sha}))
                bad = verify_candidate(tampered, provenance_path=fake_prov, registry_path=reg_path)
                self.assertIn("Fixture manifest digest mismatch", bad["checks"][3]["summary"])
                self.assertEqual(bad["checks"][5]["status"], "blocked")
                ents_avx = [*ents, (f"{bname}/Contents/Win64/AVXProcessor.dll", b"MZ" + b"\x00" * 128)]
                avx_sha = write_deterministic_zip(avx_zip, ents_avx)
                avx_prov = work / f"{fx_name}_bad_avx_prov.json"
                pdoc = json.loads(prov1.read_text(encoding="utf-8"))
                avx_prov.write_text(json.dumps({**pdoc, "zip_sha256": avx_sha}) + "\n", encoding="utf-8")
                rep_avx = verify_candidate(avx_zip, provenance_path=avx_prov, registry_path=reg_path, run_rt_replay=False)
                self.assertFalse(rep_avx["admitted"])
                st_avx = {c["id"]: c["status"] for c in rep_avx["checks"]}
                self.assertEqual(st_avx["no_plugin_source_in_release_zip"], "failed")

                # Negative B: Bloated (>128 KiB) non-stub Win64/GenericMultiCoreProcessor.dll must be rejected
                bloat_zip = work / f"{fx_name}_bad_stub.zip"
                ents_bloat = [
                    (n, (b"MZ" + b"\x00" * (WIN_STUB_MAX_BYTES + 1024)) if n.endswith("GenericMultiCoreProcessor.dll") else d)
                    for n, d in ents
                ]
                bloat_sha = write_deterministic_zip(bloat_zip, ents_bloat)
                bloat_prov = work / f"{fx_name}_bad_stub_prov.json"
                bloat_prov.write_text(json.dumps({**pdoc, "zip_sha256": bloat_sha}) + "\n", encoding="utf-8")
                rep_bloat = verify_candidate(bloat_zip, provenance_path=bloat_prov, registry_path=reg_path, run_rt_replay=False)
                self.assertFalse(rep_bloat["admitted"])
                st_bloat = {c["id"]: c["status"] for c in rep_bloat["checks"]}
                self.assertEqual(st_bloat["elf_and_pe_static_gate"], "failed")

                # Negative B2: Registry capability & Linux entry enforcement (fixed_sample_rate / sidechain / entry mismatch)
                bad_cap_reg = work / f"{fx_name}_bad_cap_reg.json"
                bad_cap_doc = json.loads(reg_path.read_text(encoding="utf-8"))
                for row in bad_cap_doc["plugins"]:
                    if row["family"] == fam_id:
                        row["capabilities"].update(fixed_sample_rate=44100, sidechain=True)
                bad_cap_reg.write_text(json.dumps(bad_cap_doc, indent=2) + "\n", encoding="utf-8")
                rep_cap = verify_candidate(zip1, provenance_path=prov1, registry_path=bad_cap_reg, run_rt_replay=False)
                self.assertFalse(rep_cap["admitted"])
                st_cap = {c["id"]: c["status"] for c in rep_cap["checks"]}
                self.assertEqual(st_cap["registry_and_ledger_policy"], "failed")
                if fam_id == "RFS0":
                    # The alternative policy is legal in isolation but contradicts the sealed contract.
                    bad_cap_doc["plugins"][-1]["capabilities"] = {"topology": "causal_window", "fault_policy": "mute_smooth"}
                    bad_cap_reg.write_text(json.dumps(bad_cap_doc), encoding="utf-8")
                    bad = verify_candidate(zip1, provenance_path=prov1, registry_path=bad_cap_reg, run_rt_replay=False)
                    self.assertEqual(bad["checks"][2]["status"], "passed")
                    self.assertIn("compute.topology differs", bad["checks"][3]["summary"])
                    self.assertIn("compute.fault_policy differs", bad["checks"][3]["summary"])

            # Negative C: `#ifdef _WIN32` in plugin DSP source must be rejected by hygiene!
            bad_win = work / "bad_win32_dsp"
            shutil.copytree(SDK_ROOT / "tests/ref_plugins/ref_direct", bad_win)
            c_file = bad_win / "src/process.c"
            c_file.write_text("#ifdef _WIN32\nint bad_win = 1;\n#endif\n" + c_file.read_text(encoding="utf-8"),
                              encoding="utf-8", newline="\n")
            h_rep = run_hygiene_checks(bad_win)
            self.assertEqual(h_rep["status"], "failed")
            h_map = {c["id"]: c["status"] for c in h_rep["checks"]}
            self.assertEqual(h_map["pure_linux_dsp_no_win32_ifdef"], "failed")

            # Negative D: rt_preload.c catches real malloc + pthread_mutex_lock inside C DSP callback
            bad_rt_c = work / "bad_rt.c"
            bad_rt_so = work / "bad_rt.so"
            rt_pre_so = work / "rt_preload.so"
            _run(["gcc", "-std=c11", "-O2", "-shared", "-fPIC", str(SDK_ROOT / "wsg_sdk/probes/rt_preload.c"),
                  "-ldl", "-lpthread", "-o", str(rt_pre_so)], work)
            bad_wcfg = work / "bad_wcfg.json"
            bad_wcfg.write_text(json.dumps({
                "mode": "rt_audit", "elf_path": str(bad_rt_so), "preload_path": str(rt_pre_so),
                "routes": [{"component": "BADM", "entry": "BadProc", "num_inputs": 1, "num_outputs": 1, "states": 4,
                            "packets": {"default": "00" * 16, "tuned": "00" * 16, "stress": "00" * 16, "active": "00" * 16,
                                        "invalid": "00" * 16, "bypass": "00" * 16, "mute": "00" * 16}}],
            }), encoding="utf-8")
            env_rt = {**os.environ, "LD_PRELOAD": str(rt_pre_so), "PYTHONPATH": str(SDK_ROOT)}
            bad_rt_c.write_text(
                '#include <pthread.h>\n#include <stdint.h>\n#include <stdlib.h>\n'
                'typedef struct { float *data; int32_t stride; int32_t format; uint64_t r[2]; } Buf;\n'
                'static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;\n'
                'void BadProc(const Buf *in, int64_t ni, int64_t frames, Buf *out, int64_t no,\n'
                '             void *env, const void *coef, void *st, void *ext, const void *tm) {\n'
                '    (void)in;(void)ni;(void)no;(void)env;(void)coef;(void)st;(void)ext;(void)tm;\n'
                '    pthread_mutex_lock(&g_m);\n'
                '    void *p = malloc(32); free(p);\n'
                '    pthread_mutex_unlock(&g_m);\n'
                '    for (int64_t i = 0; i < frames; ++i) out[0].data[i] = 0.0f;\n'
                '}\n',
                encoding="utf-8",
            )
            _run(["gcc", "-std=c11", "-O0", "-shared", "-fPIC", str(bad_rt_c), "-lpthread", "-o", str(bad_rt_so)], work)
            bad_out = json.loads(_run([sys.executable, "-O", "-B", "-m", "wsg_sdk", "_rt-worker", str(bad_wcfg)], work, env=env_rt).stdout)
            self.assertGreater(bad_out["totals"]["malloc"], 0)
            self.assertGreater(bad_out["totals"]["free"], 0)
            self.assertGreater(bad_out["totals"]["pthread_mutex_lock"], 0)

            # Negative E: sdk_lock.json mismatch, legacy keys, & legacy passive_compute registry flag rejected
            bad_reg = work / "bad_passive_reg.json"
            bad_reg.write_text(json.dumps({
                "schema": 1,
                "plugins": [{
                    "repository": "openwsg/wpapi-sdk",
                    "family": "SNGN",
                    "bundle": "OpenWSG Native Gain.bundle",
                    "guid": "7ea7416c-f315-4a16-a18b-e8bb34011d90",
                    "components": {"Nx1A": "ProcessLevel"},
                    "capabilities": {"topology": "sample_block", "fault_policy": "bypass_dry", "passive_compute": True},
                }],
                "retired": [],
            }), encoding="utf-8")
            with self.assertRaises(ValueError):
                load_registry(bad_reg)
            bad_lock = work / "bad_lock.json"
            bad_lock.write_text(json.dumps({"repository": "openwsg/wpapi-sdk", "sdk_commit": "0" * 40}), encoding="utf-8")
            with self.assertRaises(ValueError):
                verify_sdk_lock(SDK_ROOT, bad_lock)
            legacy_lock = work / "legacy_lock.json"
            legacy_lock.write_text(json.dumps({
                "repository": "openwsg/wpapi-sdk",
                "sdk_commit": git_head(SDK_ROOT) or ("a" * 40),
                "min_sdk_commit": "a" * 40,
            }), encoding="utf-8")
            with self.assertRaises(ValueError):
                load_sdk_lock(legacy_lock)

    def check_bench(self, bundle, archive, admission, name, negatives):
        reports = {}
        for target in (bundle, archive):
            cmd = [sys.executable, "-O", "-B", "-m", "wsg_sdk", "bench", str(target)]
            doc = json.loads(_run(cmd, SDK_ROOT).stdout)
            self.assertEqual(doc["status"], "passed", doc["summary"])
            reports[target.suffix] = images = doc["evidence"]["images"]
            self.assertEqual(set(images), {"XLMC_bench", "XLAV_bench"})
            for image in images.values():
                self.assertEqual(image["normalized_khz"], 3_000_000)
                self.assertGreater(image["host_tsc_khz"], 0)
                self.assertEqual(len(image["totals"]), 37)
                self.assertFalse(any(image["totals"].values()))
                self.assertEqual(len(image["routes"]), 12)  # mono/stereo × two formats × three rates (44.1/48/96 kHz)
                for row in image["routes"]:
                    self.assertEqual(set(row["variable"]), {"1", "7", "8", "31", "32", "64", "193"})
                    for key, n in (("fixed_8", 256), ("variable_all", 7 * 128)):
                        self.assertEqual(row[key]["cpu_cycles_3ghz"]["n"], n)
                    for pair in (row["fixed_8"], row["variable_all"], *row["variable"].values()):
                        for kind, khz in (("cpu_cycles_3ghz", 3_000_000), ("wall_cycles_3ghz", image["host_tsc_khz"])):
                            stats = pair[kind]
                            marks = [stats[k] for k in ("p50", "p90", "p95", "p99", "p99.9", "max")]
                            self.assertEqual(marks, sorted(marks))
                            self.assertGreater(marks[0], 0)
                            self.assertAlmostEqual(stats["max"], stats["raw_max"] * 3_000_000 / khz, delta=1)
        if dest := os.getenv("WSG_TEST_REPORT_DIR"):
            evidence = dict(admission=admission, bench=reports, pack_negatives=negatives)
            (Path(dest) / f"{name}.json").write_text(json.dumps(evidence), encoding="utf-8")


if __name__ == "__main__":
    unittest.main(verbosity=2)
