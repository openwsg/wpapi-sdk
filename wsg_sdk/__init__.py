"""OpenWSG Pure SoundGrid Server WPAPI SDK: Linux DSP and Win64 control shell."""
from __future__ import annotations

import hashlib, sys
from pathlib import Path

sys.dont_write_bytecode = True

VERSION = "1.0.0"
POLICY_REV = "openwsg-pure-server-v1.0"
PKG_DIR = Path(__file__).resolve().parent
SDK_ROOT = PKG_DIR.parent

PROVENANCE_12_FIELDS: tuple[str, ...] = (
    "plugin_id", "version", "source_commit", "sdk_commit", "build_profile", "bundle_sha256",
    "zip_sha256", "contract_sha256", "fixtures_sha256", "verifier_sha", "policy_rev", "registry_sha256",
)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _files_digest(root, files, *, normalize_lf=False):
    h = hashlib.sha256()
    for p in files:
        rel, raw = p.relative_to(root).as_posix(), p.read_bytes()
        if normalize_lf:
            raw = raw.replace(b"\r\n", b"\n")
        h.update(f"{rel}\0{len(raw)}\0".encode("utf-8"))
        h.update(raw)
        h.update(b"\n")
    return h.hexdigest()


def verifier_digest() -> str:
    """Compute canonical SHA-256 over all SDK modules and native probes."""
    from .model import WAVES_PROFILES
    exports = {SDK_ROOT / "docs" / (p["export_profile"] + ".csv") for p in WAVES_PROFILES.values()}
    files = sorted([*PKG_DIR.glob("*.py"), *(PKG_DIR / "probes").glob("*.[ch]*"),
                    *(SDK_ROOT / "profiles").glob("*.json"), SDK_ROOT / "docs/waves_profiles.json", *exports])
    return _files_digest(SDK_ROOT, files, normalize_lf=True)
