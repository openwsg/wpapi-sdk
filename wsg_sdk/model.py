"""Single authoritative OpenWSG model: artifact digests, `sdk_lock.json`, marketplace
`registry.json` & `releases.json`, `WsgAudioBuffer` ABI, and `plugin.yaml` + `Contents/` contracts."""
from __future__ import annotations

import ctypes as C, fnmatch, hashlib, json, os, re, subprocess as sp, uuid, yaml
from itertools import product
from pathlib import Path
from typing import Any
from xml.etree import ElementTree as ET

from . import SDK_ROOT, _files_digest, sha256_bytes
from .resources import (
    DEFAULT_RESOURCES, MAX_PARAMETERS, ProcessTable, UniqueMap, V17_RESOURCE_DIRS, emit_registry_inc,
    emit_sfwp_tier2_assets_inc, emit_tier2_assets_inc, parse_gui_registry, parse_page_tables,
    parse_parameter, parse_uint, read_xml, registration, require, validate_v17_resources, xml_text,
)

ENV_VAR, EXPECTED_SDK_REPO, MIN_WAVES = "WPAPI_SDK", "openwsg/wpapi-sdk", "17.1.42"
DSP_HEADERS = (".h", ".hpp", ".inc", ".inl")
WSG_SG17_TAG1_FLOAT32, WSG_PCM16, WSG_FLOAT32 = 1, 3, 4
WSG_AUDIO_BUFFER_SIZE = 32
_HEX40 = re.compile(r"^[0-9a-f]{40}\Z")
_HEX64 = re.compile(r"^[0-9a-f]{64}\Z")
_FOURCC_RE = re.compile(r"^[A-Za-z0-9]{4}\Z")
_VERSION_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,63}\Z")
_OPENWSG_REPO_RE = re.compile(r"^openwsg/[a-z0-9][a-z0-9._-]*\Z")
PLACEHOLDER_FOURCCS = frozenset({"TPL0", "TPLM", "TPLS"})
_ALLOWED_PLUGIN_KEYS = frozenset({"repository", "family", "bundle", "guid", "components", "capabilities", "reserved"})
_ALLOWED_RETIRED_KEYS = frozenset({"family", "components", "guid", "bundle", "repository", "reason", "retired_utc"})
_ALLOWED_BOOL_CAPS = frozenset({"sidechain", "cue_link", "stateful", "async_compute"})
_ABOLISHED_CAPS = frozenset({"server_dsp_with_win_preview", "passive_compute"})
_REGISTRY_POLICIES = {
    "sample_block": ("bypass_dry", "mute_smooth"), "causal_window": ("bypass_dry", "mute_smooth"),
    "cross_instance_coeff": ("hold_safe_coeffs",), "waveform_stream": ("bypass_dry",),
}
_ACCELD = ("acceld_isolated_cpu", "acceld_gpu")
_BACKENDS = {
    "sample_block": ("host_cpu_direct",), "causal_window": ("host_cpu_direct", *_ACCELD),
    "cross_instance_coeff": ("host_cpu_direct", "host_cpu_simd_pool", *_ACCELD), "waveform_stream": _ACCELD,
}
_TIMING = ("delay_samples", "hop_frames", "lookahead_frames", "xfade_margin_frames")

class WsgAudioBuffer(C.Structure):
    _fields_ = [("data", C.c_void_p), ("stride", C.c_int32), ("format", C.c_int32), ("reserved", C.c_uint64 * 2)]

if C.sizeof(WsgAudioBuffer) != WSG_AUDIO_BUFFER_SIZE:
    raise RuntimeError(f"WsgAudioBuffer ABI size mismatch: {C.sizeof(WsgAudioBuffer)} != 32")

def sha256_file(path: Path) -> str:
    with Path(path).open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def canonical_sha256(obj: Any) -> str:
    return sha256_bytes(json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8"))

def bundle_digest(bundle_dir: Path) -> str:
    """Single authoritative `.bundle` SHA-256 across all relative POSIX paths and raw bytes."""
    bundle_dir = Path(bundle_dir).resolve(strict=True)
    require(bundle_dir.is_dir() and bundle_dir.name.endswith(".bundle"), f"Invalid bundle directory: {bundle_dir}")
    files = sorted((p for p in bundle_dir.rglob("*") if p.is_file()), key=lambda p: p.relative_to(bundle_dir).as_posix())
    require(bool(files), f"Empty bundle directory: {bundle_dir}")
    return _files_digest(bundle_dir, files)

def _read_json(path: Path, read=Path.read_bytes) -> Any:
    def unique(pairs):
        out = dict(pairs)
        require(len(out) == len(pairs), "Duplicate JSON key")
        return out
    return json.loads(read(path), object_pairs_hook=unique)

WAVES_PROFILES = _read_json(SDK_ROOT / "docs/waves_profiles.json")
PLATFORM_PROFILES = {p.stem: _read_json(p) for p in sorted((SDK_ROOT / "profiles").glob("*.json"))}

def _check_version_str(ver: str) -> str:
    require(isinstance(ver, str) and bool(_VERSION_RE.fullmatch(ver)) and ".." not in ver, f"Invalid plugin version: {ver!r}")
    return ver

def parse_waves_version(v: str) -> tuple[int, ...]:
    require(isinstance(v, str) and bool(re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", v)), f"Invalid Waves version: {v!r}")
    parts = tuple(map(int, v.split(".")))
    require(parts >= tuple(map(int, MIN_WAVES.split("."))), f"Waves {v} below minimum {MIN_WAVES}")
    return parts

def waveslib_profile(v: str) -> dict[str, Any]:
    parse_waves_version(v)
    require(v in WAVES_PROFILES, f"Unregistered WavesLib profile: {v}")
    return WAVES_PROFILES[v]

def platform_profile(v: str = MIN_WAVES) -> dict[str, Any]:
    name = waveslib_profile(v).get("platform_profile", "waves_v17")
    require(name in PLATFORM_PROFILES, f"Unregistered platform profile: {name}")
    return PLATFORM_PROFILES[name]

def compatibility(v: str) -> dict[str, Any]:
    pp = platform_profile(v)
    return dict(min_waves_version=pp["min_waves_version"], waveslib_profile=v, sgs_abi=pp["sgs_abi"], tested_hosts=[])

def waves_dependency(info: ET.Element, target: str | None = None) -> str:
    (api,), (internal,), (full,) = (info.findall("Versions/" + k) for k in ("APIVersion", "InternalVersion", "WavesLibExternalVersion"))
    win, = info.findall("DynamicPluginLibName[@OS='Win'][@arch='64']")
    v = (full.text or "").rpartition(".")[0]
    p = waveslib_profile(v)
    require((api.text, internal.text) == (p["info_schema"], p["gui_schema"]) and
            full.text in (p["full_build_ver"], *p.get("other_builds", ())) and
            win.text == f'WavesLib1_{v}.framework/Versions/A/{p["dll_name"]}', f"Inconsistent WavesLib dependency: {v}")
    if target is not None and target != v:
        require(parse_waves_version(target) >= parse_waves_version(v), f"Cannot downgrade WavesLib {v} to {target}")
        p = waveslib_profile(target)
        api.text, internal.text, full.text = p["info_schema"], p["gui_schema"], p["full_build_ver"]
        win.text = f'WavesLib1_{target}.framework/Versions/A/{p["dll_name"]}'
        for node in info.findall("DynamicPluginLibName"):
            if node.get("OS") in ("Mac", "Linux"):
                node.text = (node.text or "").replace(f"WavesLib1_{v}.framework", f"WavesLib1_{target}.framework")
    return v

def git_args(repo_dir: Path | str) -> list[str]:
    p = Path(repo_dir)
    if os.name != "nt" and (dot := p / ".git").is_file():
        raw = dot.read_text(encoding="utf-8", errors="ignore").strip().removeprefix("gitdir:").strip()
        if len(raw) > 3 and raw[1:3] in (":/", ":\\"):
            return ["--no-optional-locks", f"--git-dir=/mnt/{raw[0].lower()}/{raw[3:].replace(chr(92), '/')}", f"--work-tree={p}"]
    return ["--no-optional-locks", "-C", str(p)]

def git_head(repo_dir: Path | str) -> str | None:
    try:
        proc = sp.run(["git", *git_args(repo_dir), "rev-parse", "HEAD"], capture_output=True, text=True, check=False, timeout=10)
    except (OSError, sp.SubprocessError):
        return None
    sha = proc.stdout.strip() if proc.returncode == 0 else ""
    return sha if _HEX40.match(sha) else None

def load_sdk_lock(lock_path: Path | str, *, read=Path.read_bytes) -> dict[str, str]:
    p = Path(str(lock_path).strip()).expanduser().resolve()
    doc = _read_json(p, read)
    require(isinstance(doc, dict), f"Invalid SDK lock {p}: must be a JSON object")
    extra = sorted(set(doc) - {"repository", "sdk_commit", "sdk_archive_sha256"})
    missing = sorted({"repository", "sdk_commit"} - set(doc))
    require(not extra, f"Invalid SDK lock {p}: forbidden key(s): {', '.join(extra)}")
    require(not missing, f"Invalid SDK lock {p}: missing key(s): {', '.join(missing)}")
    require(doc["repository"] == EXPECTED_SDK_REPO, f"Invalid SDK lock {p}: repository must be {EXPECTED_SDK_REPO!r}")
    for key, pattern, size in (("sdk_commit", _HEX40, 40), ("sdk_archive_sha256", _HEX64, 64)):
        if key in doc:
            require(isinstance(doc[key], str) and bool(pattern.match(doc[key])),
                    f"Invalid SDK lock {p}: {key} must be {size}-char lowercase hex")
    return doc

def verify_sdk_lock(sdk_root: Path | str, lock_path: Path | str) -> dict[str, str]:
    resolved = Path(str(sdk_root).strip()).expanduser().resolve()
    if not (resolved / "wsg_sdk/__init__.py").is_file():
        raise FileNotFoundError(f"Invalid WPAPI SDK at {resolved}: missing wsg_sdk/__init__.py")
    lock = load_sdk_lock(lock_path)
    if (resolved / ".git").exists():
        head = git_head(resolved)
        require(head is not None, f"Unable to read git HEAD in {resolved}")
        require(head == lock["sdk_commit"],
                f"WPAPI SDK commit mismatch at {resolved}: lock requires {lock['sdk_commit']}, actual HEAD is {head}")
    return lock

def find_sdk(explicit: Path | str | None = None, *, lock_path: Path | str | None = None) -> Path:
    raw = (str(explicit) if explicit is not None else os.environ.get(ENV_VAR, "")).strip()
    if explicit is not None and not raw: raise FileNotFoundError("Invalid WPAPI SDK (from explicit): empty path")
    cand = Path(raw).expanduser().resolve() if raw else SDK_ROOT
    if not (cand / "wsg_sdk/__init__.py").is_file():
        raise FileNotFoundError(f"Invalid WPAPI SDK at {cand}: missing wsg_sdk/__init__.py")
    if lock_path is not None: verify_sdk_lock(cand, lock_path)
    return cand

def _claim_fourcc(code: Any, label: str, seen: set[str], *, forbid_placeholder: bool = True) -> str:
    require(isinstance(code, str) and bool(_FOURCC_RE.fullmatch(code)), f"{label}: invalid FourCC {code!r}")
    require(not (forbid_placeholder and code in PLACEHOLDER_FOURCCS),
            f"{label}: template placeholder FourCC {code!r} cannot be registered")
    require(code not in seen, f"{label}: duplicate or colliding FourCC {code!r}")
    seen.add(code)
    return code

def _claim_bundle(bundle: Any, label: str, seen: set[str]) -> None:
    require(isinstance(bundle, str) and bool(bundle.strip()) and "/" not in bundle and "\\" not in bundle
            and ".." not in bundle and bundle == bundle.strip(), f"{label}: invalid bundle filename {bundle!r}")
    folded = bundle.casefold()
    require(folded.endswith(".bundle") and len(folded) > 7 and folded not in seen,
            f"{label}: invalid or colliding bundle {bundle!r}")
    seen.add(folded)

def _claim_guid(raw: Any, label: str, seen: set[uuid.UUID]) -> None:
    require(isinstance(raw, str), f"{label}: invalid LicenseGUID {raw!r}")
    val = uuid.UUID(raw)
    require(val not in seen, f"{label}: colliding LicenseGUID {raw!r}")
    seen.add(val)

def validate_registry_doc(doc: Any) -> dict[str, Any]:
    """Single authoritative validator for OpenWSG marketplace `registry.json`."""
    require(isinstance(doc, dict) and set(doc) == {"schema", "plugins", "retired"}
            and type(doc["schema"]) is int and doc["schema"] == 1
            and isinstance(doc["plugins"], list) and bool(doc["plugins"]) and isinstance(doc["retired"], list),
            "Registry must define exact schema 1 with non-empty 'plugins' and 'retired' lists")
    by_family: dict[str, dict[str, Any]] = {}
    seen_fourccs, seen_guids, seen_bundles = set(), set(), set()
    for row in doc["plugins"]:
        require(isinstance(row, dict) and set(row) <= _ALLOWED_PLUGIN_KEYS, f"Invalid active plugin entry: {row!r}")
        fam = _claim_fourcc(row.get("family"), "family", seen_fourccs)
        comps = row.get("components")
        require(isinstance(comps, dict) and bool(comps) and all(isinstance(v, str) and v.strip() for v in comps.values()),
                f"{fam}: 'components' must map FourCCs to non-empty entry symbols")
        for c in comps: _claim_fourcc(c, fam, seen_fourccs)
        _claim_guid(row.get("guid"), fam, seen_guids)
        _claim_bundle(row.get("bundle"), fam, seen_bundles)
        caps = row.get("capabilities")
        require(isinstance(caps, dict), f"{fam}: invalid capabilities {caps!r}")
        if bad_caps := sorted(_ABOLISHED_CAPS & set(caps)):
            raise ValueError(f"{fam}: abolished legacy capability {bad_caps[0]!r} present (use 'async_compute' where applicable)")
        topology, policy = caps.get("topology"), caps.get("fault_policy")
        require(isinstance(topology, str) and topology in _REGISTRY_POLICIES, f"{fam}: invalid topology {topology!r}")
        require(policy in _REGISTRY_POLICIES[topology], f"{fam}: invalid fault_policy {policy!r} for {topology}")
        if topology in ("sample_block", "waveform_stream"):
            require(caps.get("async_compute", False) is (topology == "waveform_stream"), f"{fam}: invalid async_compute for {topology}")
        for k, v in caps.items():
            if k in ("topology", "fault_policy"): continue
            ok_cap = (type(v) is int and 8000 <= v <= 192000) if k == "fixed_sample_rate" else (k in _ALLOWED_BOOL_CAPS and type(v) is bool)
            require(ok_cap, f"{fam}: invalid capability {k}={v!r}")
        reserved, repo = row.get("reserved", False), row.get("repository")
        require(type(reserved) is bool and not ((repo is not None or not reserved) and (not isinstance(repo, str) or not _OPENWSG_REPO_RE.fullmatch(repo))),
                f"{fam}: invalid reserved/repository binding {repo!r}")
        by_family[fam] = row

    for idx, entry in enumerate(doc["retired"]):
        label = f"retired[{idx}]"
        require(isinstance(entry, dict) and set(entry) <= _ALLOWED_RETIRED_KEYS
                and isinstance(entry.get("reason"), str) and bool(entry["reason"].strip()),
                f"{label}: invalid retired entry, keys, or reason")
        raw_c = entry.get("components")
        require(raw_c is None or (isinstance(raw_c, (dict, list)) and bool(raw_c)),
                f"{label}: 'components' must be a non-empty list or object")
        codes = ([entry["family"]] if entry.get("family") is not None else []) + (list(raw_c) if raw_c else [])
        for c in codes: _claim_fourcc(c, label, seen_fourccs, forbid_placeholder=False)
        if entry.get("guid") is not None: _claim_guid(entry["guid"], label, seen_guids)
        if entry.get("bundle") is not None: _claim_bundle(entry["bundle"], label, seen_bundles)
        require(entry.get("repository") is None or (isinstance(entry["repository"], str) and bool(_OPENWSG_REPO_RE.fullmatch(entry["repository"]))),
                f"{label}: invalid retired repository {entry.get('repository')!r}")
        require(bool(codes or entry.get("guid") is not None or entry.get("bundle") is not None),
                f"{label}: retired entry must freeze at least one of family, components, guid, or bundle")
    return {"plugins": by_family, "retired": doc["retired"], "registry_sha256": canonical_sha256(doc),
            "active_families": sorted(by_family), "active_count": len(by_family), "retired_count": len(doc["retired"])}

def load_registry(registry_path: Path) -> tuple[dict[str, dict[str, Any]], str]:
    info = validate_registry_doc(_read_json(Path(registry_path).resolve(strict=True)))
    return info["plugins"], info["registry_sha256"]

def load_ledger(ledger_path: Path) -> dict[tuple[str, str], dict[str, Any]]:
    doc = _read_json(Path(ledger_path).resolve(strict=True))
    require(isinstance(doc, dict), "Expected a release ledger object")
    if "releases" not in doc:
        require(all(isinstance(v, dict) for v in doc.values()), "Invalid release versions")
        return {(pid, ver): dict(plugin_id=pid, version=ver, zip_sha256=str(digest))
                for pid, versions in doc.items() for ver, digest in versions.items()}
    require(isinstance(doc["releases"], list), "Expected a list of releases")
    out: dict[tuple[str, str], dict[str, Any]] = {}
    for r in doc["releases"]:
        key = (r.get("plugin_id"), r.get("version")) if isinstance(r, dict) else (None, None)
        require(all(isinstance(k, str) and k.strip() for k in key), "Invalid release ledger entry")
        require(key not in out, f"Duplicate release ledger entry: {key}")
        out[key] = r
    return out

def check_ledger_immutability(ledger_path: Path, plugin_id: str, version: str, zip_sha256: str) -> tuple[bool, str]:
    try: existing = load_ledger(ledger_path).get((plugin_id, version))
    except (OSError, ValueError, RecursionError) as exc: return False, f"Invalid release ledger: {exc}"
    if existing is None: return True, "new_version_allowed"
    if existing.get("status") == "withdrawn": return False, f"version {plugin_id}@{version} was withdrawn and cannot be reused"
    if existing.get("zip_sha256") != zip_sha256:
        return False, f"version_reuse_different_zip: ledger has {existing.get('zip_sha256')}, candidate has {zip_sha256}"
    return True, "identical_zip_idempotent"

def _component_registry(resources: Path) -> tuple[ET.Element, list[str], dict[str, str], dict[str, list[str]], list[str], dict[str, str]]:
    decls = read_xml(resources / "AlgXML/1001.xml", "cALGORITHMs").findall("cALGORITHM")
    mains = [d for d in decls if not d.get("SubComp")]
    families = [xml_text(d.find("AlgType")) for d in mains]
    require(bool(families) and len(set(families)) == len(families) and all(_FOURCC_RE.fullmatch(f) for f in families),
            "AlgXML: invalid/duplicate family")
    groups, links = {}, {}
    for node in decls:
        if node in mains: continue
        rel = node.findall("Relation")
        require(len(rel) == 1 and bool(re.fullmatch(r"[1-9][0-9]*", rel[0].get("ID", ""))), "AlgXML: invalid Relation")
        nfam = xml_text(node.find("AlgType")) or (families[0] if len(families) == 1 else "")
        require(nfam in families, "AlgXML: unknown family for SubComp")
        srcs = [xml_text(i) for i in node.findall("PresetCompatibleSubComp")]
        for comp in (node.get("SubComp") or "").split(","):
            require(bool(_FOURCC_RE.fullmatch(comp)) and comp not in groups and comp not in families,
                    f"AlgXML: invalid/duplicate component {comp}")
            groups[comp], links[comp] = (nfam, rel[0].get("ID", "1")), srcs
    compatible = {dst: [k for k in groups if groups[k] == groups[dst] or k in links[dst]] for dst in groups}
    return mains[0], list(groups), {k: v[1] for k, v in groups.items()}, compatible, families, {k: v[0] for k, v in groups.items()}

def _plugin_info(contents: Path):
    info = read_xml(contents / "Info.xml", "PluginInfoDefault")
    dep = waves_dependency(info)
    return info, _check_version_str(info.findtext("Versions/PluginExternalVersion") or ""), (info.findtext("CompanyInfo/VendorName") or "").strip(), dep

def _parameters(resources: Path):
    domains = {}
    pages = sorted(resources.glob("ParamXML/*.xml"), key=lambda p: (int(p.stem), p.name))
    require(resources / "ParamXML/1000.xml" in pages, "Missing ParamXML/1000.xml")
    for page in pages:
        for dom in map(parse_parameter, read_xml(page, "Parameter_List").findall("Parameter")):
            require(dom["id"] not in domains, f"Duplicate parameter {dom['id']}")
            domains[dom["id"]] = dom
    return domains

def _resolve_sync(sync, params):
    groups = {"local_monitor_params": set(), "trigger_params": set()}
    require(isinstance(sync, dict) and sync.keys() <= groups.keys(), "sync: invalid mapping or unknown key")
    for key, patterns in sync.items():
        require(isinstance(patterns, list), f"sync.{key} must be a list")
        for pattern in patterns:
            require(isinstance(pattern, str) and pattern.strip(), f"sync.{key}: expected a non-empty pattern")
            hits = {i for i, name in enumerate(params) if fnmatch.fnmatchcase(name, pattern)}
            require(hits, f"sync.{key}: no parameter matches {pattern!r}")
            groups[key].update(hits)
    require(groups["local_monitor_params"].isdisjoint(groups["trigger_params"]), "sync: parameter groups must be disjoint")
    return {k: sorted(v) for k, v in groups.items()}

def _external(route):
    return [dict(space=x["space"], size=parse_uint(x["size"], "theSize"),
                 access=parse_uint(x["access_count"] or "0", "accessCount"), cyclic=bool(x["cyclic"])) for x in route.external]

def extract_bundle_contract(bundle_or_project: Path) -> dict[str, Any]:
    """Extract canonical runtime XML contract and `contract_sha256` from `Contents/`."""
    root = Path(bundle_or_project).resolve(strict=True)
    c = root / "Contents" if (root / "Contents").is_dir() else root
    r = c / "Resources"
    info, version, vendor, dep = _plugin_info(c)
    item, = yaml.load((c / "manifest.yaml").read_text(encoding="utf-8"), Loader=UniqueMap).values()
    name, guid = str(item["name"]), str(uuid.UUID(str(info.findtext("LicenseGUID") or "")))
    require(str(uuid.UUID(str(item["guid"]))) == guid and str(item["version"]) == version, "manifest/Info.xml mismatch")
    decl, ids, _, _, families, comp_family = _component_registry(r)
    require(xml_text(decl.find("AlgName")) == name, "AlgName != plugin name")
    pt = ProcessTable(r / "ProcessXML")
    routes_doc = []
    for comp, kind, plat in product(ids, ("raPI", "nsPI"), ("Win", "Linux")):
        rt = pt.select(comp, kind, plat, "x86")
        f = rt.fields
        routes_doc.append(dict(component=comp, kind=kind, os=plat, entry=f["ProcessFunctionName"],
                               num_inputs=f["NumInputs"], num_sidechain_inputs=f["NumSideChainInputs"],
                               num_outputs=f["NumOutputs"], max_sample_rate=f["MaxSampleRate"],
                               coefs=f["Coefs"], states=f["States"], external=_external(rt)))
    params_doc = [dict(name=dom["id"], label=dom["values"][0], units=dom["values"][1], min=dom["values"][2],
                       max=dom["values"][3], initial=dom["values"][4], reset=dom["reset"], resolution=dom["resolution"],
                       step=dom["values"][5], scale_type=dom["scale"], choices=dom["choices"]) for dom in _parameters(r).values()]
    require(0 < len(params_doc) <= MAX_PARAMETERS, "Invalid parameter count")
    contract_payload = dict(schema=1, plugin_id=families[0], families=families, name=name, vendor=vendor, version=version,
                            guid=guid, waveslib=dep, components=ids, component_families=comp_family,
                            param_count=len(params_doc), parameters=params_doc, routes=routes_doc)
    return {**contract_payload, "contract_sha256": canonical_sha256(contract_payload)}

def _resolve_contained(repo_dir: Path, rel_manifest: str) -> Path:
    require(isinstance(rel_manifest, str) and bool(rel_manifest.strip()) and not Path(rel_manifest).is_absolute(),
            f"Invalid manifest path: {rel_manifest!r}")
    p = (repo_dir / rel_manifest).resolve()
    require(p.is_relative_to(repo_dir.resolve()), f"Manifest escapes repository: {rel_manifest!r}")
    return p

def _verified_files(manifest: Path, *, engine: bool, read=Path.read_bytes):
    base = manifest.parent.resolve()
    doc = _read_json(manifest, read)
    files = doc.get("files", {}) if engine else doc
    require(isinstance(files, dict) and (not engine or bool(files)), f"Invalid or empty manifest: {manifest}")
    for rel, meta in sorted(files.items()):
        require(isinstance(rel, str) and bool(rel.strip()) and not Path(rel).is_absolute() and isinstance(meta, dict),
                f"Invalid manifest entry: {rel!r}")
        path = (base / rel).resolve()
        require(path.is_relative_to(base), f"Manifest path escapes directory: {rel!r}")
        data = read(path)
        size, sha = len(data), sha256_bytes(data)
        require(type(meta.get("bytes")) is int and size == meta["bytes"] and sha == meta.get("sha256"),
                f"Manifest mismatch on {rel}: size={size}/{meta.get('bytes')} sha={sha}/{meta.get('sha256')}")
        yield rel, path, size, sha

def verify_engine_manifest_file(repo_dir: Path, rel_manifest: str, *, read=Path.read_bytes) -> dict[str, str]:
    return {name: sha for name, _, _, sha in _verified_files(_resolve_contained(repo_dir, rel_manifest), engine=True, read=read)}

def verify_assets_manifest_file(repo_dir: Path, rel_manifest: str, *, read=Path.read_bytes) -> dict[str, str]:
    return _model_assets(_resolve_contained(repo_dir, rel_manifest), read=read)[1]

def _model_assets(manifest: Path, *, read=Path.read_bytes):
    items, hashes, total = {}, {}, 0
    for name, path, size, sha in _verified_files(manifest, engine=False, read=read):
        key = re.sub(r"[^a-z0-9_]", "_", Path(name).stem.lower())
        require(bool(key) and not key[0].isdigit() and key not in items, f"Invalid or colliding asset key {key!r} ({name})")
        hashes[name] = sha
        total += size
        items[key] = dict(path=path, file=f"{key}.bin", kind="model", version=1, format="bytes", shape=[size], bytes=size, sha256=sha)
    ident = {k: {fk: fv for fk, fv in v.items() if fk not in ("path", "file")} for k, v in items.items()}
    return {"id": canonical_sha256(ident), "total_bytes": total, "items": items}, hashes

def validate_compute(compute: Any) -> dict[str, Any]:
    """Validate plugin.yaml compute (§2.1, §3.3); preserve declared backend preference order."""
    require(isinstance(compute, dict), "compute must be a mapping")
    extra = compute.keys() - {"topology", "backends", "fault_policy", *_TIMING}
    require(not extra, f"compute: unsupported fields {extra}")
    topology, backends = compute.get("topology"), compute.get("backends")
    require(isinstance(topology, str) and topology in _BACKENDS, f"compute.topology: invalid {topology!r}")
    require(isinstance(backends, list) and bool(backends), "compute.backends must be a non-empty list")
    for backend in backends:
        require(backend in _BACKENDS[topology], f"compute.backends: {backend!r} incompatible with {topology}")
    require(len(backends) == len(set(backends)), "compute.backends: duplicate backend")
    require(compute.get("fault_policy") in ("bypass_dry", "hold_safe_coeffs", "mute_smooth"), "Invalid compute.fault_policy")
    for key in _TIMING:
        if topology == "waveform_stream" or key in compute:
            value, minimum = compute.get(key), 1 if key == "hop_frames" else 0
            require(type(value) is int and value >= minimum, f"compute.{key} must be an integer >= {minimum}")
    if topology == "waveform_stream":
        delay, hop, lookahead, margin = (compute[key] for key in _TIMING)
        require(delay - hop - lookahead - margin >= 32, "compute.waveform_stream: F_max = D - H - L - K must be >= 32")
    if topology == "cross_instance_coeff":
        require(compute.get("delay_samples", 0) == 0, "compute.cross_instance_coeff requires delay_samples = 0")
    return compute

def _parse_contents_core(c: Path, min_rate: int, version_override: Any = None) -> dict[str, Any]:
    r = c / "Resources"
    cfg_res, _ = registration(r)
    read_xml(r / "DAEFlags/1000.xml", "DAEFlags", default=DEFAULT_RESOURCES["DAEFlags/1000.xml"])
    require(cfg_res.get("Redirection") == {"InfoXML/1000.xml": "../../Info.xml"}, "Unsupported InfoXML redirection")
    for f in r.glob("*/*"):
        if f.parent.name in V17_RESOURCE_DIRS: continue
        require(f.is_file() and f.suffix == cfg_res["Extensions"].get(f.parent.name) and f.stem.isdigit(), f"Unmapped resource {f}")
    v17 = validate_v17_resources(c)
    decl, ids, groups, compatible, families, comp_family = _component_registry(r)
    _, xml_version, vendor, dep = _plugin_info(c)
    version = _check_version_str(xml_version if version_override is None else version_override)
    name = xml_text(decl.find("AlgName"))
    pt = ProcessTable(r / "ProcessXML")
    routes, win_kernels, linux_kernels, linux_names, layout_map = [], {}, {}, {}, {}
    for comp in ids:
        for kind in ("raPI", "nsPI"):
            win, lin = pt.select(comp, kind, "Win", "x86"), pt.select(comp, kind, "Linux", "x86")
            wf, lf = win.fields, lin.fields
            diffs = {k for k in (set(wf) | set(lf)) if wf.get(k) != lf.get(k)}
            require(diffs <= {"ProcessFunctionName"} and win.external == lin.external,
                    f"ProcessXML {comp}/{kind}: Win vs Linux wire layout mismatch: {sorted(diffs)}")
            side, num_out, max_rate = wf["NumSideChainInputs"], wf["NumOutputs"], wf["MaxSampleRate"]
            main_in = wf["NumInputs"] - side
            require(8000 <= min_rate <= max_rate <= 192000, f"Invalid sample rate bounds {min_rate}..{max_rate}")
            layout_map.setdefault((main_in, num_out), comp)
            w_entry, l_entry = wf["ProcessFunctionName"], lf["ProcessFunctionName"]
            shape = (main_in, num_out, side, max_rate)
            for kernels, entry in ((win_kernels, w_entry), (linux_kernels, l_entry)):
                shapes = kernels.setdefault(entry, [])
                if shape not in shapes: shapes.append(shape)
            require(linux_names.setdefault(w_entry, l_entry) == l_entry, f"Ambiguous Linux alias {w_entry}")
            require(linux_names.setdefault(l_entry, l_entry) == l_entry, f"Linux alias shadows {l_entry}")
            routes.append(dict(component=comp, family=comp_family[comp], kind=kind, external=_external(win),
                               linux_entry=l_entry, linux_coefs=lf["Coefs"], linux_states=lf["States"],
                               linux_max_rate=lf["MaxSampleRate"], **wf))
    route_layout_sha = canonical_sha256([
        dict(component=rt["component"], kind=rt["kind"], coefs=rt["Coefs"], states=rt["States"],
             max_rate=rt["MaxSampleRate"], win_entry=rt["ProcessFunctionName"], linux_entry=rt["linux_entry"],
             main_inputs=rt["NumInputs"] - rt["NumSideChainInputs"], side_inputs=rt["NumSideChainInputs"],
             outputs=rt["NumOutputs"], external=rt["external"]) for rt in routes
    ])
    domains = _parameters(r)
    params = {pid: dom.pop("values") for pid, dom in domains.items()}
    scales = {pid: dom["scale"] for pid, dom in domains.items()}
    gui_pages = sorted((r / "GUIXML").glob("*.xml"))
    require(bool(gui_pages) and [p.stem for p in gui_pages] == [str(1000 + i) for i in range(len(gui_pages))],
            "GUIXML pages must be consecutive from 1000.xml")
    panel = parse_gui_registry([read_xml(p, "GUITree") for p in gui_pages], params, ids, domains)
    panel["mapping"], panel["toolbar"] = parse_page_tables(r, ids, panel), v17["toolbar"]
    for preset in read_xml(r / "Presets/1000.xml", "PresetXMLTree").findall("Preset"):
        sc = preset.findtext("PresetHeader/PluginSubComp") or ""
        require(sc in comp_family and preset.get("GenericType") == comp_family[sc], "Preset identity mismatch")
        for bank in ("SETUP_A", "SETUP_B"):
            vals = list(map(float, (preset.findtext(f"PresetData[@Setup='{bank}']/Parameters") or "").split()))
            require(len(vals) == len(params) and all(meta[2] <= a <= meta[3] and (not domains[k]["choices"] or a.is_integer())
                    for (k, meta), a in zip(params.items(), vals)), f"Invalid preset values in {bank}")
    return dict(
        name=name, vendor=vendor, version=version, dependency=dep, family=families[0],
        families=families, component_families=comp_family, components=ids, routes=routes,
        route_layout_sha256=route_layout_sha, params=params, scales=scales, domains=domains,
        **panel, v17_resources=v17, tier2_assets=v17["tier2_assets"],
        preset_relations=groups, preset_sources=compatible, win_kernels=win_kernels,
        linux_kernels=linux_kernels, linux_aliases={a: b for a, b in linux_names.items() if a != b},
        mono=layout_map.get((1, 1), ids[0]), stereo=layout_map.get((2, 2), ids[-1]),
        expand=layout_map.get((1, 2)), min_sample_rate=min_rate,
        registry_inc=emit_registry_inc(dict(preset_sources=compatible, domains=domains, **panel)),
        tier2_inc=emit_tier2_assets_inc(v17["tier2_assets"]),
        sfwp_tier2_inc=emit_sfwp_tier2_assets_inc(v17["tier2_assets"]),
    )

def bundle_control_model(bundle_dir: Path, proc_doc: dict[str, Any]) -> dict[str, Any]:
    """Synthesize source-free control-plane descriptors from a `.bundle` + `contract/contract.json`."""
    c = (Path(bundle_dir) / "Contents").resolve(strict=True)
    core = _parse_contents_core(c, int(proc_doc.get("min_sample_rate", 44100)))
    assets_id = proc_doc.get("assets_id")
    cap = max(len(core["params"]), 16)
    return dict(core, assets={"id": str(assets_id)} if assets_id else {}, mode="block", direct=False,
                block=True, xlav=(c / "Linux64/XLAV").is_file(), capacity=cap)

def parse_plugin_project(repo_dir: Path, profile: str = "release", *, contents_override: Path | None = None) -> dict[str, Any]:
    """Parse and strictly validate a Pure SoundGrid Server plugin repository (`plugin.yaml` + `Contents/`)."""
    repo_dir = Path(repo_dir).resolve(strict=True)
    pyaml = repo_dir / "plugin.yaml"
    require(pyaml.is_file(), f"Missing required plugin.yaml in {repo_dir}")
    cfg = yaml.load(pyaml.read_text(encoding="utf-8"), Loader=UniqueMap)
    require(isinstance(cfg, dict) and cfg.get("schema") == 1, "plugin.yaml: schema must equal 1")
    required = {"schema", "plugin_id", "repository", "bundle_name", "release_zip", "dsp"}
    optional = {"template_placeholder", "engine_manifest", "profiles", "extra_package_files", "compute", "sync", "rt_active"}
    require(required <= cfg.keys(), f"plugin.yaml: missing required keys {required - cfg.keys()}")
    require(cfg.keys() <= required | optional, f"plugin.yaml: unsupported keys {cfg.keys() - required - optional}")
    compute = validate_compute(cfg["compute"]) if "compute" in cfg else None
    profiles_cfg = cfg.get("profiles") or {"release": {"publishable": True, "defines": {}}}
    require(profile in profiles_cfg, f"plugin.yaml: unknown build profile {profile!r}")
    pmeta = profiles_cfg[profile]
    engine = cfg.get("engine_manifest")
    engine_hashes = verify_engine_manifest_file(repo_dir, str(engine)) if engine else {}
    dsp = cfg["dsp"]
    require(isinstance(dsp, dict) and dsp.get("mode") in ("direct", "block"), "plugin.yaml: dsp.mode must be 'direct' or 'block'")
    require("legacy_exceptions" not in dsp, "plugin.yaml: dsp.legacy_exceptions is unsupported")
    require(dsp.get("xlav_isa", "avx") in ("avx", "avx2"), "plugin.yaml: dsp.xlav_isa must be 'avx' or 'avx2'")
    mode, xlav = dsp["mode"], bool(dsp.get("xlav", True))
    min_rate, cxx_std = int(dsp.get("min_sample_rate", 44100)), int(dsp.get("cxx_standard", 17))
    require(cxx_std in (17, 20), "plugin.yaml: dsp.cxx_standard must be 17 or 20")
    manifest = dsp.get("assets_manifest")
    assets_info, model_hashes = _model_assets(_resolve_contained(repo_dir, str(manifest)).resolve(strict=True)) if manifest else ({}, {})

    c = (contents_override if contents_override is not None else (repo_dir / "Contents")).resolve(strict=True)
    core = _parse_contents_core(c, min_rate, pmeta["version"] if "version" in pmeta else None)
    family, name, params, domains, routes = core["family"], core["name"], core["params"], core["domains"], core["routes"]
    require(family == cfg["plugin_id"], f"plugin.yaml plugin_id ({cfg['plugin_id']}) != AlgXML family ({family})")
    require(f"{name}.bundle" == cfg["bundle_name"], f"bundle_name {cfg['bundle_name']!r} != {name + '.bundle'!r}")
    require(not ("rt_active" in cfg and "rt_active" in dsp), "Declare rt_active only once")
    active = cfg.get("rt_active", dsp.get("rt_active", {}))
    require(isinstance(active, dict), "rt_active must map parameter names to numbers")
    for key, value in active.items():
        require(key in params, f"rt_active: unknown parameter {key!r}")
        lo, hi = params[key][2:4]
        require(type(value) in (int, float) and lo <= value <= hi and (not domains[key]["choices"] or value == int(value)),
                f"rt_active: invalid {key}={value!r} (range {lo}..{hi})")
    capacity = len(params) if mode == "direct" else max(len(params), 16)
    require(0 < capacity <= MAX_PARAMETERS, "Parameter capacity out of bounds")
    if mode == "block":
        require(all(rt["Coefs"] == capacity + 4 for rt in routes), "Block DSP Coefs must equal capacity + 4")

    route_layout_sha = core["route_layout_sha256"]
    proc_contract_payload = dict(schema=1, plugin_id=family, mode=mode, min_sample_rate=min_rate,
                                 parameters=list(params.keys()), route_layout_sha256=route_layout_sha, assets_id=assets_info.get("id"))
    if compute is not None: proc_contract_payload["compute"] = compute
    author_contract_payload = dict(schema=1, plugin_yaml={k: v for k, v in cfg.items() if k != "profiles"},
                                   build_profile=profile, route_layout_sha256=route_layout_sha)
    author_contract_sha = canonical_sha256(author_contract_payload)
    proc_contract_payload["author_contract_sha256"] = author_contract_sha
    proc_contract_sha = canonical_sha256(proc_contract_payload)
    return dict(
        repo_dir=repo_dir, cfg=cfg, profile=profile, profile_meta=pmeta, compute=compute, rt_active=active,
        publishable=bool(pmeta.get("publishable", profile == "release")), **core,
        sync=_resolve_sync(cfg.get("sync", {}), params), mode=mode, direct=(mode == "direct"), block=(mode == "block"),
        xlav=xlav, cxx_standard=cxx_std, capacity=capacity, assets=assets_info, model_hashes=model_hashes,
        engine_hashes=engine_hashes, processor_contract={**proc_contract_payload, "contract_sha256": proc_contract_sha},
        processor_contract_sha256=proc_contract_sha,
        author_contract={**author_contract_payload, "author_contract_sha256": author_contract_sha},
        author_contract_sha256=author_contract_sha,
    )
