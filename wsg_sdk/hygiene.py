"""Repository hygiene, zero-`assert`, LF, and Pure Server `#ifdef _WIN32` DSP ban (`wsg_sdk/hygiene.py`)."""
from __future__ import annotations

import ast, json, re, subprocess as sp, yaml
from contextlib import ExitStack
from pathlib import Path
from typing import Any

from .model import DSP_HEADERS, git_args, load_sdk_lock, verify_assets_manifest_file, verify_engine_manifest_file
from .resources import UniqueMap, require

FORBIDDEN_DIR_RE = re.compile(r"(?i)^(?:outputs?|__pycache__|\.pytest_cache|.*(?:_fix\d*|backup|old|tmp))$")
HARDCODED_PATH_RE = re.compile(r"(?i)(?:[A-Za-z]:\\Users\\[A-Za-z0-9_.-]+|/mnt/[a-z]/Users/[A-Za-z0-9_.-]+|/home/[A-Za-z0-9_.-]+)")
WIN32_IFDEF_RE = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef|elif)\b[^\n]*\b(?:_WIN32|_WIN64|WIN32|WSG_WINDOWS_V17)\b", re.M)
DSP_EXTS = frozenset({*DSP_HEADERS, ".c", ".cpp", ".cc", ".cxx", ".C"})
TEXT_EXTS = DSP_EXTS | {".py", ".md", ".json", ".yaml", ".yml", ".xml", ".txt", ".S", ".rs", ".toml", ".sh", ".sv", ".vh", ".cs"}
ALLOW_ZERO_BYTE = frozenset({".gitkeep", ".keep", "__init__.py", "py.typed"})
SKIP_UNTRACKED_TOP = frozenset({".git", "build", "dist", "third_party", "__pycache__"})
MAX_UNDECLARED_BINARY_BYTES = 5 * 1024 * 1024


def run_hygiene_checks(repo_dir: Path, *, tracked_only: bool = False) -> dict[str, Any]:
    """Run all non-short-circuiting OpenWSG repository hygiene & Pure Server architecture checks."""
    repo = Path(repo_dir).resolve(strict=True)
    indexed = tracked_only and (repo / ".git").exists()
    oids: dict[str, str] = {}
    sizes: dict[str, int] = {}
    with ExitStack() as stack:
        batch = None
        if indexed:
            gargs = git_args(repo)
            ls = sp.check_output(["git", *gargs, "ls-files", "-s", "-z"], timeout=15)
            for rec in ls.decode("utf-8").split("\0"):
                if rec:
                    meta, rel = rec.split("\t", 1)
                    oids[rel] = meta.split()[1]
            files = [repo / rel for rel in oids]
            if oids:
                chk = sp.check_output(["git", *gargs, "cat-file", "--batch-check"],
                                      input="".join(f"{oid}\n" for oid in oids.values()).encode("ascii"), timeout=30)
                for rel, ln in zip(oids, chk.decode("ascii").splitlines(), strict=True):
                    parts = ln.split()
                    sizes[rel] = int(parts[2]) if len(parts) >= 3 and parts[2].isdigit() else 0
                batch = stack.enter_context(sp.Popen(
                    ["git", *gargs, "cat-file", "--batch"], stdin=sp.PIPE, stdout=sp.PIPE))
        else:
            files = [p for p in sorted(repo.rglob("*")) if p.is_file() and p.relative_to(repo).parts[0] not in SKIP_UNTRACKED_TOP]

        def read(path: Path) -> bytes:
            if not indexed:
                return Path(path).read_bytes()
            rel = Path(path).resolve().relative_to(repo).as_posix()
            oid = oids.get(rel)
            require(bool(oid) and batch is not None, f"Untracked manifest file: {rel}")
            batch.stdin.write(f"{oid}\n".encode("ascii"))
            batch.stdin.flush()
            hdr = batch.stdout.readline().decode("ascii").split()
            require(len(hdr) >= 3 and hdr[1] == "blob", f"Missing git blob for {rel}")
            data = batch.stdout.read(int(hdr[2]))
            batch.stdout.read(1)
            return data

        plugin = repo / "plugin.yaml"
        cfg = yaml.load(read(plugin), Loader=UniqueMap) if plugin in files else {}
        dsp = (cfg.get("dsp") if isinstance(cfg, dict) else None) or {}
        declared_assets: set[Path] = set()
        if dsp.get("assets_manifest") and (manifest := (repo / str(dsp["assets_manifest"])).resolve()) in files:
            if manifest.is_relative_to(repo):
                base = manifest.parent.resolve()
                for name in json.loads(read(manifest)):
                    cand = (base / name).resolve()
                    if not Path(name).is_absolute() and cand.is_relative_to(base):
                        declared_assets.add(cand)
        sources = {repo / s for s in (dsp.get("entry"), *dsp.get("sources", ()), "src/block_algorithm.hpp") if s}
        includes = tuple(repo / d for d in dsp.get("include_dirs", ()))
        dirs = {s for f in files for s in f.relative_to(repo).parts[:-1]}
        bad_patterns = [f"dir:{s}" for s in sorted(dirs) if FORBIDDEN_DIR_RE.match(s)]
        zero_bytes, oversized, hardcoded_paths, python_guards, win32_dsp_hits, lock_and_engine_errs = [], [], [], [], [], []
        for f in files:
            rel = f.relative_to(repo).as_posix()
            if cfg and f.suffix in {".py", ".sh"}: bad_patterns.append(f"script:{rel}")
            raw = read(f) if f.suffix in TEXT_EXTS else None
            sz = len(raw) if raw is not None else (sizes[rel] if indexed else f.stat().st_size)
            if sz == 0 and f.name not in ALLOW_ZERO_BYTE: zero_bytes.append(rel)
            if sz > MAX_UNDECLARED_BINARY_BYTES and f.resolve() not in declared_assets: oversized.append(f"{rel} ({sz} B)")
            if raw is not None:
                if b"\r\n" in raw: python_guards.append(f"CRLF:{rel}")
                txt = raw.decode("utf-8", errors="replace")
                if f.name != "hygiene.py" and HARDCODED_PATH_RE.search(txt): hardcoded_paths.append(rel)
                if f.suffix == ".py":
                    try:
                        tree = ast.parse(raw, filename=rel)
                        python_guards.extend(f"{rel}:{n.lineno}: forbidden assert" for n in ast.walk(tree) if isinstance(n, ast.Assert))
                    except SyntaxError as exc:
                        python_guards.append(f"{rel}: syntax error: {exc}")
                included = f.suffix in DSP_EXTS and any(f.is_relative_to(d) for d in includes)
                if cfg and (f in sources or included or (f.parent == repo and f.suffix in DSP_HEADERS)) and WIN32_IFDEF_RE.search(txt):
                    win32_dsp_hits.append(rel)

        def check(name, validate, *args):
            try: validate(*args, read=read)
            except Exception as exc: lock_and_engine_errs.append(f"{name}: {exc}")
        if (lock := repo / "sdk_lock.json") in files: check(lock.name, load_sdk_lock, lock)
        if isinstance(cfg, dict) and (engine := cfg.get("engine_manifest")): check("engine_manifest", verify_engine_manifest_file, repo, str(engine))
        if assets_mf := dsp.get("assets_manifest"): check("assets_manifest", verify_assets_manifest_file, repo, str(assets_mf))

    findings = dict(forbidden_patterns=bad_patterns, zero_byte_files=zero_bytes, oversized_undeclared_artifacts=oversized,
                    hardcoded_local_paths=hardcoded_paths, python_no_assert_and_lf=python_guards,
                    pure_linux_dsp_no_win32_ifdef=win32_dsp_hits, lock_and_engine_manifests=lock_and_engine_errs)
    checks = [dict(id=k, status="failed" if v else "passed", findings=v) for k, v in findings.items()]
    return {"status": "passed" if all(c["status"] == "passed" for c in checks) else "failed",
            "repo": str(repo), "tracked_only": tracked_only, "scanned_files": len(files), "checks": checks}
