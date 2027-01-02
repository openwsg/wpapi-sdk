"""Pure Linux `Coefs` Fixture Generator, Sealed Provenance Verifier & Deterministic Release Packager."""
from __future__ import annotations

import os, shutil, struct, subprocess as sp, tempfile, zipfile
from pathlib import Path, PurePosixPath
from typing import Any

from . import SDK_ROOT
from .build import _plugin_include_flags, _write_json, _write_parameter_ids
from .model import (
    _read_json, bundle_digest, canonical_sha256, extract_bundle_contract, git_head,
    load_registry, parse_plugin_project, sha256_bytes, sha256_file,
)
from .resources import read_xml, require

FIXED_ZIP_DATETIME = (2026, 1, 1, 0, 0, 0)
FORBIDDEN_SOURCE_SUFFIXES = frozenset({
    ".c", ".cpp", ".cc", ".cxx", ".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".tpp", ".s",
})


def _check_release_path(name: str) -> None:
    path = PurePosixPath(name)
    require("project" not in path.parts, f"Forbidden project/ path in release ZIP: {name}")
    require(path.suffix.lower() not in FORBIDDEN_SOURCE_SUFFIXES, f"Forbidden source file in release ZIP: {name}")


def verify_source_free_zip(zip_path: Path) -> None:
    with zipfile.ZipFile(zip_path) as zf:
        for name in zf.namelist():
            _check_release_path(name.replace("\\", "/"))


def write_deterministic_zip(zip_path: Path, entries: list[tuple[str, Path | bytes]]) -> str:
    """Write a bit-reproducible, source-free release ZIP and return its SHA-256."""
    normalized: dict[str, bytes] = {}
    for raw_arc, payload in entries:
        arc = raw_arc.replace("\\", "/").lstrip("/")
        require(bool(arc) and arc not in normalized, f"Duplicate or empty archive path: {raw_arc!r}")
        _check_release_path(arc)
        normalized[arc] = payload.read_bytes() if isinstance(payload, Path) else bytes(payload)
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    if zip_path.exists():
        zip_path.unlink()
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for arc, data in sorted(normalized.items()):
            zi = zipfile.ZipInfo(arc, date_time=FIXED_ZIP_DATETIME)
            zi.compress_type, zi.create_system = zipfile.ZIP_DEFLATED, 3
            mode = 0o755 if "/Contents/Linux64/" in f"/{arc}" else 0o644
            zi.external_attr = (0o100000 | mode) << 16
            zf.writestr(zi, data)
    verify_source_free_zip(zip_path)
    return sha256_file(zip_path)


def verify_repack_determinism(entries: list[tuple[str, Path | bytes]], expected_sha256: str) -> None:
    with tempfile.TemporaryDirectory(prefix="wsg-detzip-") as td:
        second_sha = write_deterministic_zip(Path(td) / "repack_check.zip", entries)
        if second_sha != expected_sha256:
            raise RuntimeError(f"Non-deterministic ZIP detected: first={expected_sha256}, second={second_sha}")


def _preset_vectors(m, bundle_dir):
    defaults = [float(meta[4]) for meta in m["params"].values()]
    tuned = []
    for _lbl, _unit, lo, hi, init, step in m["params"].values():
        mid = lo + 0.5 * (hi - lo)
        snapped = min(hi, max(lo, lo + round((mid - lo) / step) * step))
        tuned.append(float(snapped if snapped != init else hi))
    vectors = dict(default=defaults, tuned=tuned, mute=defaults, bypass=defaults,
                   active=[float(m["rt_active"].get(k, meta[4])) for k, meta in m["params"].items()],
                   stress=[float(meta[3]) for meta in m["params"].values()])
    presets_xml = read_xml(bundle_dir / "Contents/Resources/Presets/1000.xml", "PresetXMLTree")
    for idx, pnode in enumerate(presets_xml.findall("Preset")[:4]):
        raw_vals = (pnode.findtext("PresetData[@Setup='SETUP_A']/Parameters") or "").split()
        if len(raw_vals) == len(defaults):
            vectors[f"preset_{idx}"] = list(map(float, raw_vals))
    return vectors


def _direct_encoder(m, tmp, row=None):
    _write_parameter_ids(tmp, m)
    tag = f"{row['component']}_{row['kind']}" if row else "shared"
    exe = tmp / f"enc_{tag}"
    defs = ["-DWSG_LINUX_XLMC_EXPERIMENTAL", f"-DWSG_FIXTURE_RATE={m['min_sample_rate']}"]
    if row is not None:
        defs += ["-DWSG_ENC_EMPTY"] if row["Coefs"] == 0 else [f"-DWSG_ENC_COMP={row['component']}", f"-DWSG_ENC_KIND={row['kind']}"]
    sp.run([os.environ.get("WSG_LINUX_CXX", "g++"), f"-std=c++{m['cxx_standard']}", "-O2",
            f"-I{SDK_ROOT / 'include'}", f"-I{tmp}", *_plugin_include_flags(m), *defs,
            SDK_ROOT / "wsg_sdk/probes/encode.cpp", "-lm", "-o", exe], cwd=tmp, check=True)
    # Pass exact IEEE-754 hex floats (parsed losslessly by C++17 std::strtod).
    return lambda rate, vals, mute, bypass: sp.check_output(
        [exe, str(rate), str(mute), str(bypass), *(float(v).hex() for v in vals)])


def _replay_packets(m, bundle_dir):
    """Encode rate-specific Coefs losslessly across all replay rates and route shapes."""
    base, cap = m["min_sample_rate"], m["capacity"]
    rates = {0, base}
    for rt in m["routes"]:
        hi = rt["MaxSampleRate"]
        rates |= {hi} | {r for r in (48000, 96000) if base <= r <= hi}
    vectors = _preset_vectors(m, bundle_dir)
    multi = not m["block"] and len({rt["Coefs"] for rt in m["routes"]}) > 1
    with tempfile.TemporaryDirectory(prefix="wsg-fxenc-") as td:
        tmp = Path(td)
        def block(rate, vals, mute, bypass):
            return struct.pack(f"<4I{cap}f", rate, len(vals), mute, bypass, *vals, *([0.] * (cap - len(vals))))
        def run_enc(enc, coefs):
            out = {str(fs): {key: enc(fs, vals, int(key == "mute"), int(key == "bypass")).hex()
                             for key, vals in vectors.items() if fs or key == "default"} for fs in sorted(rates)}
            require(all(len(pkt) == 8 * coefs for row in out.values() for pkt in row.values()), "Encoded Coefs size mismatch")
            return out
        first = m["routes"][0]
        primary = run_enc(block if m["block"] else _direct_encoder(m, tmp, first if multi else None), first["Coefs"])
        per_route = ({f"{rt['component']}_{rt['kind']}": run_enc(_direct_encoder(m, tmp, rt), rt["Coefs"]) for rt in m["routes"]}
                     if multi else {})
    return primary, per_route


def generate_linux_fixtures(m: dict[str, Any], bundle_dir: Path, fixtures_dir: Path) -> dict[str, Any]:
    """Bind every replay rate and exported route packet to the same fixture digest."""
    if fixtures_dir.exists():
        shutil.rmtree(fixtures_dir)
    fixtures_dir.mkdir(parents=True)
    rate, param_count = m["min_sample_rate"], len(m["params"])
    packets, route_packets = _replay_packets(m, bundle_dir)
    files_meta = {}
    for row in m["routes"]:
        rkey = f"{row['component']}_{row['kind']}"
        src_pkts = route_packets.get(rkey, packets)[str(rate)]
        exp_bytes = row["Coefs"] * 4
        for label, data in src_pkts.items():
            pkt = bytes.fromhex(data)
            require(len(pkt) == exp_bytes, f"Encoded Coefs size {len(pkt)} != {exp_bytes} for {rkey}")
            fname = f"{rkey}_{label}.bin"
            (fixtures_dir / fname).write_bytes(pkt)
            files_meta[fname] = {"bytes": len(pkt), "sha256": sha256_bytes(pkt)}

    rt_contract = extract_bundle_contract(bundle_dir)
    b_sha = bundle_digest(bundle_dir)
    fx_manifest: dict[str, Any] = {
        "schema": 2, "plugin_id": m["family"], "build_profile": m["profile"], "bundle_sha256": b_sha,
        "contract_sha256": rt_contract["contract_sha256"],
        "author_contract_sha256": m["author_contract_sha256"],
        "processor_contract_sha256": m["processor_contract_sha256"],
        "sample_rate": rate, "count": len(files_meta), "capacity": param_count,
        "packet_bytes": m["routes"][0]["Coefs"] * 4, "files": files_meta, "replay_packets": packets,
    }
    if route_packets:
        fx_manifest["route_packets"] = route_packets
    fx_manifest["fixtures_sha256"] = canonical_sha256(fx_manifest)
    _write_json(fixtures_dir / "fixtures_manifest.json", fx_manifest)
    return fx_manifest


def run_release_negative_checks(zip_path: Path, prov_path: Path, registry_path: Path | None, ledger_path: Path | None) -> dict[str, Any]:
    from .admit import verify_candidate
    def eval_neg(z: Path, p: Path, gate: str) -> bool:
        r = verify_candidate(z, provenance_path=p, registry_path=registry_path, ledger_path=ledger_path, require_ledger=bool(ledger_path), run_rt_replay=False)
        return (not r["admitted"]) and {c["id"]: c["status"] for c in r["checks"]}.get(gate) == "failed"

    orig_prov = _read_json(prov_path)
    results: dict[str, Any] = {}
    with tempfile.TemporaryDirectory(prefix="wsg-neg-") as td:
        tmp = Path(td)
        bad_src = tmp / "bad_src.json"
        _write_json(bad_src, {**orig_prov, "source_commit": ""})
        results["cleared_source_commit"] = eval_neg(zip_path, bad_src, "build_provenance_binding")
        bad_zip = tmp / "replaced.zip"
        bad_zip.write_bytes(zip_path.read_bytes() + b"\x00")
        results["replaced_zip"] = eval_neg(bad_zip, prov_path, "build_provenance_binding")
        swap_zip, swapped, swap_entries = tmp / "swapped_fixture.zip", False, []
        with zipfile.ZipFile(zip_path, "r") as zin:
            for name in sorted(zin.namelist()):
                data = zin.read(name)
                if not swapped and name.endswith(".bin"):
                    ba = bytearray(data); ba[0] ^= 0x01; data = bytes(ba); swapped = True
                swap_entries.append((name, data))
        swap_sha = write_deterministic_zip(swap_zip, swap_entries)
        swap_prov = tmp / "swap_prov.json"
        _write_json(swap_prov, {**orig_prov, "zip_sha256": swap_sha})
        results["same_length_swapped_fixture"] = swapped and eval_neg(swap_zip, swap_prov, "contract_and_fixture_binding")
    if not all(results.values()):
        raise RuntimeError(f"Mandatory negative checks failed: {results}")
    return results


def pack_plugin_release(
    *, repo_dir: Path, release_dir: Path, registry_path: Path | None = None,
    ledger_path: Path | None = None, verify_negatives: bool = False, allow_dirty: bool = False,
) -> dict[str, Any]:
    """Pack deterministic source-free `<Release>.zip` + `provenance.json` without rewriting sealed commits."""
    repo_dir, release_dir = Path(repo_dir).resolve(strict=True), Path(release_dir).resolve(strict=True)
    m = parse_plugin_project(repo_dir, profile="release")
    build_dir = release_dir / "build"
    bundle_dir, rec_path, proc_contract_path = build_dir / m["cfg"]["bundle_name"], release_dir / "build_record.json", release_dir / "contract/contract.json"
    if not allow_dirty and (repo_dir / ".git").exists():
        dirty = sp.check_output(["git", "-C", str(repo_dir), "status", "--porcelain"], text=True).strip()
        require(not dirty, f"Working tree at {repo_dir} is dirty; commit before packing a release ZIP")
    require(bundle_dir.is_dir() and rec_path.is_file() and proc_contract_path.is_file(), f"Incomplete build under {release_dir}; run `wsg_sdk build` first")
    rec = _read_json(rec_path)
    require(rec.get("build_profile") == "release" and bool(rec.get("publishable")), "Only publishable release profile builds may be packed")
    for field, root in (("source_commit", repo_dir), ("sdk_commit", SDK_ROOT)):
        head = git_head(root)
        require(head is None or rec.get(field) == head, f"Sealed build_record {field} ({rec.get(field)}) != HEAD ({head}); rebuild")
    b_sha = bundle_digest(bundle_dir)
    require(rec.get("bundle_sha256") == b_sha, "Sealed build_record bundle_sha256 mismatch against bundle on disk")
    fixtures_dir = release_dir / "fixtures"
    manifest = _read_json(fixtures_dir / "fixtures_manifest.json")
    fx_sha = manifest.pop("fixtures_sha256")
    require(fx_sha == canonical_sha256(manifest) == rec["fixtures_sha256"], "Sealed fixture manifest mismatch")
    for name, meta in manifest["files"].items():
        require(sha256_file(fixtures_dir / name) == meta["sha256"], f"Sealed fixture mismatch: {name}")
    reg_sha = load_registry(registry_path)[1] if (registry_path and registry_path.is_file()) else rec.get("registry_sha256")
    rec_sealed = {**rec, "fixtures_sha256": fx_sha, "registry_sha256": reg_sha}
    rec_bytes = _write_json(rec_path, rec_sealed)

    entries: list[tuple[str, Path | bytes]] = [((Path(bundle_dir.name) / f.relative_to(bundle_dir)).as_posix(), f) for f in sorted(bundle_dir.rglob("*")) if f.is_file()]
    entries += [("manifest.json", build_dir / "manifest.json"), ("contract/contract.json", proc_contract_path), ("build_record.json", rec_bytes)]
    entries += [(f"fixtures/{name}", fixtures_dir / name) for name in ("fixtures_manifest.json", *manifest["files"])]
    for extra_rel in m["cfg"].get("extra_package_files", ()):
        ep = (repo_dir / str(extra_rel)).resolve(strict=True)
        require(ep.is_relative_to(repo_dir) and ep.is_file(), f"Missing extra_package_file: {extra_rel}")
        entries.append((Path(str(extra_rel)).name, ep))

    zip_path = release_dir / str(m["cfg"]["release_zip"])
    zip_sha = write_deterministic_zip(zip_path, entries)
    verify_repack_determinism(entries, zip_sha)
    prov = {
        "schema": 1, "repository": m["cfg"]["repository"], "plugin_id": m["family"],
        "version": m["version"], "build_profile": "release", "source_commit": rec["source_commit"],
        "sdk_commit": rec["sdk_commit"], "bundle_sha256": b_sha, "zip_sha256": zip_sha,
    }
    prov_path = release_dir / "provenance.json"
    _write_json(prov_path, prov)
    neg_results = run_release_negative_checks(zip_path, prov_path, registry_path, ledger_path) if verify_negatives else {}
    return {**rec_sealed, "zip_path": str(zip_path), "zip_sha256": zip_sha, "provenance_path": str(prov_path), "negative_checks": neg_results}
