"""OpenWSG Pure Server toolchain."""
from __future__ import annotations

import argparse, json, sys
from pathlib import Path

from .admit import CYCLE_LIMITS, bench, run_linux_rt_worker, verify_candidate
from .build import build_plugin
from .hygiene import run_hygiene_checks
from .model import find_sdk, git_head, load_sdk_lock
from .pack import pack_plugin_release


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="python3 -O -B -m wsg_sdk", description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_b = sub.add_parser("build", help="Build Linux DSP + Win64 LV1 control shell on Linux in one command")
    p_b.add_argument("repo", nargs="?", type=Path, default=Path("."))
    p_b.add_argument("--out", type=Path, default=Path("build/release"))
    p_b.add_argument("--profile", default="release")
    p_b.add_argument("--waveslib", help="Registered X.Y.Z target >= Info.xml baseline (default: 17.1.42 for reference plugins)")
    p_b.add_argument("--pack-zip", action="store_true")

    p_p = sub.add_parser("pack", help="Pack deterministic source-free release ZIP from a sealed release build")
    p_p.add_argument("repo", nargs="?", type=Path, default=Path("."))
    p_p.add_argument("--release-dir", type=Path, default=Path("build/release"))
    p_p.add_argument("--allow-dirty", action="store_true")

    p_a = sub.add_parser("admit", help="Independently verify a release candidate ZIP")
    p_a.add_argument("candidate", type=Path)
    p_a.add_argument("--provenance", type=Path, required=True)
    for parser in (p_b, p_p, p_a):
        parser.add_argument("--registry", type=Path)
        parser.add_argument("--ledger", type=Path)
    for parser in (p_b, p_p):
        parser.add_argument("--verify-negatives", action="store_true")
    p_a.add_argument("--require-ledger", action="store_true")
    p_a.add_argument("--no-rt-replay", action="store_true")
    p_a.add_argument("--physical-sgs", action="store_true", help="Disable peak recheck on physical servers")
    p_a.add_argument("--no-peak-recheck", dest="peak_recheck", action="store_false")
    p_a.add_argument("--out", type=Path, default=None)
    for parser in (p_a, p_b):
        parser.add_argument("--strict-glibc", action="store_const", const=(2, 14), help="Require GLIBC <= 2.14")
    for key, default in CYCLE_LIMITS.items():
        p_a.add_argument("--" + key.replace("_", "-"), type=int, default=None, help=f"3 GHz cycle limit (default {default})")

    p_bench = sub.add_parser("bench", help="Measure fixed and variable block cycles normalized to 3.0 GHz")
    p_bench.add_argument("bundle_or_zip", type=Path)

    p_h = sub.add_parser("hygiene", help="Run zero-assert, LF, Pure Server no-WIN32-DSP, and manifest checks")
    p_h.add_argument("--repo", type=Path, default=Path("."))
    p_h.add_argument("--tracked-only", action="store_true")

    p_l = sub.add_parser("locate", help="Verify WPAPI SDK path and optional sdk_lock.json")
    p_l.add_argument("--sdk", type=Path, default=None)
    p_l.add_argument("--lock", type=Path, default=None)

    p_w = sub.add_parser("_rt-worker")
    p_w.add_argument("config", type=Path)

    args = ap.parse_args(argv)

    if args.cmd == "_rt-worker":
        print(json.dumps(run_linux_rt_worker(args.config)))
        return 0
    if args.cmd == "build":
        if args.verify_negatives and not args.pack_zip:
            ap.error("build --verify-negatives requires --pack-zip")
        rep = build_plugin(args.repo, args.out, profile=args.profile, waveslib=args.waveslib, registry_path=args.registry,
                           strict_glibc=args.strict_glibc, ledger_path=args.ledger, pack_zip=args.pack_zip,
                           verify_negatives=args.verify_negatives)
    elif args.cmd == "pack":
        rep = pack_plugin_release(repo_dir=args.repo, release_dir=args.release_dir, registry_path=args.registry,
                                  ledger_path=args.ledger, verify_negatives=args.verify_negatives, allow_dirty=args.allow_dirty)
    elif args.cmd == "bench":
        rep = bench(args.bundle_or_zip)
    elif args.cmd == "admit":
        limits = {k: v for k in CYCLE_LIMITS if (v := getattr(args, k)) is not None}
        if limits and min(limits.values()) < 0:
            ap.error("cycle limits must be non-negative")
        rep = verify_candidate(args.candidate, provenance_path=args.provenance, registry_path=args.registry,
                               cycle_limits=limits or None, strict_glibc=args.strict_glibc, physical_sgs=args.physical_sgs,
                               peak_recheck=args.peak_recheck, ledger_path=args.ledger, require_ledger=args.require_ledger,
                               run_rt_replay=not args.no_rt_replay)
    elif args.cmd == "hygiene":
        rep = run_hygiene_checks(args.repo, tracked_only=args.tracked_only)
    else:
        sdk = find_sdk(args.sdk, lock_path=args.lock)
        rep = {"sdk_root": str(sdk), "sdk_commit": git_head(sdk), **({"lock": load_sdk_lock(args.lock)} if args.lock else {})}
    encoded = json.dumps(rep, indent=2, ensure_ascii=False) + "\n"
    if args.cmd == "admit" and args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(encoded, encoding="utf-8", newline="\n")
    sys.stdout.write(encoded)
    return int(not rep.get("admitted", True) or rep.get("status", "passed") != "passed")


if __name__ == "__main__":
    raise SystemExit(main())
