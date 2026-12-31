"""Gate 6 counterexamples through the actual Linux RT replay subprocesses."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from wsg_sdk.admit import CYCLE_LIMITS, _Replay, _compile_and_run_linux_replay, _stats
from wsg_sdk.model import canonical_sha256


class TestAdmissionReplay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix="wsg-gate6-")
        cls.addClassCleanup(tmp.cleanup)
        cls.stage = Path(tmp.name)
        cls.bundle = cls.stage / "Demo.bundle"
        elf = cls.bundle / "Contents/Linux64/XLMC"
        elf.parent.mkdir(parents=True)
        subprocess.run([
            os.getenv("WSG_LINUX_CC", "gcc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-DWSG_LINUX_XLMC_EXPERIMENTAL", "-I", ROOT / "include", "-shared", "-fPIC", "-Wl,-Bsymbolic",
            ROOT / "tests/linux_rt/admit_v42.c", "-lm", "-o", elf,
        ], cwd=cls.stage, check=True)

    def replay(self, *, max_rate=48000, invalid="-", limits=None, **faults):
        def packet(rate, fault):
            return struct.pack("<I", rate | (ord(fault) << 24)).hex()

        packets = {"0": {"default": packet(0, invalid)}}
        for rate in (48000, 96000):
            if rate <= max_rate:
                packets[str(rate)] = {label: packet(rate, faults.get(label, "-"))
                                      for label in ("default", "tuned", "stress", "active", "mute", "bypass")}
        fx = self.stage / "fixtures"
        fx.mkdir(exist_ok=True)
        doc = {"sample_rate": 48000, "replay_packets": packets}
        doc["fixtures_sha256"] = canonical_sha256(doc)
        (fx / "fixtures_manifest.json").write_text(json.dumps(doc))
        for name, pkt in packets["48000"].items():
            (fx / f"DEMO_nsPI_{name}.bin").write_bytes(bytes.fromhex(pkt))
        contract = self.stage / "contract"
        contract.mkdir(exist_ok=True)
        (contract / "contract.json").write_text(json.dumps(dict(min_sample_rate=48000, mode="direct")))
        route = dict(os="Linux", kind="nsPI", component="DEMO", entry="Run", num_inputs=1,
                     num_outputs=1, states=4, coefs=1, max_sample_rate=max_rate)
        return _compile_and_run_linux_replay(self.stage, self.bundle, {"routes": [route]}, fx, cycle_limits=limits)

    def rejected(self, reason, **case):
        report = self.replay(**case)
        self.assertEqual(report["status"], "failed", report["summary"])
        self.assertIn(reason, report["summary"])
        if dest := os.getenv("WSG_TEST_REPORT_DIR"):
            with (Path(dest) / "rejections.jsonl").open("a", encoding="utf-8") as stream:
                print(json.dumps(dict(test=self.id(), case=case, summary=report["summary"])), file=stream)
        return report

    def test_nearest_rank_and_normalization(self):
        # A single outlier affects the maximum but not the 99th percentile.
        row = _stats([180001] + [28800] * 99, 2_400_000)
        self.assertEqual(row["p99"], 36_000)
        self.assertEqual(row["max"], 225_002)
        self.assertEqual(_stats([162000], 3_600_000)["max"], 135_000)

    def test_48_only_ignores_96_limit(self):
        report = self.replay(limits={"max_96000": 1})
        self.assertEqual(report["status"], "passed", report["summary"])
        audit = report["evidence"]["images"]["XLMC_rt_audit"]
        self.assertCountEqual([(r["sample_rate"], r["format"]) for r in audit["routes"]], [(48000, 1), (48000, 4)])
        self.assertTrue(all(r["fail_silent"] and r["mxcsr_restored"] for r in audit["routes"]))

    def test_wall_only_spike_is_observable_but_not_charged(self):
        # Native timer separation is tested with a real sleep in hooks_v42.cpp.
        # Inject exact boundary values here so no scheduler jitter can mask a wrong gate.
        class BoundaryReplay(_Replay):
            def __init__(self, fs):
                self.fs, self.coef = fs, {"invalid", "stress"}
                self.error_id = "boundary"

            def call(self, label, **kwargs):
                cpu = CYCLE_LIMITS[f"max_{self.fs}"] if label == "stress" else 36_000
                return cpu, 6_000_000

            def mute_peak(self, n):
                return 0.

        for rate in (48000, 96000):
            errors = []
            row = BoundaryReplay(rate).audit(3_000_000, CYCLE_LIMITS, errors)
            self.assertEqual(errors, [])
            self.assertEqual(row["cycles"]["stress"]["wall_at_cpu_peak_3ghz"], 6_000_000)
            self.assertEqual(row["cycles"]["default"]["cpu_cycles_3ghz"]["p99"], 36_000)

    def test_active_peak_and_hooks(self):
        self.rejected("max_48000", active="S")
        report = self.rejected("sched_yield", active="Y")
        audit = report["evidence"]["images"]["XLMC_rt_audit"]
        self.assertEqual(audit["phases"]["active"]["sched_yield"], 2 * 384)

    def test_scheduler_hook_in_tuned_packet(self):
        self.rejected("sched_yield", tuned="Y")

    def test_fail_silent_for_each_poison(self):
        for poison in ("N", "F"):
            with self.subTest(poison=poison):
                self.rejected("fail-silent", invalid=poison)

    def test_mxcsr_leak_on_subnormal_only(self):
        self.rejected("MXCSR", default="M")

    def test_subnormal_inflation(self):
        self.rejected("subnormal inflation", default="D")

    def test_default_p99_independent_of_peak_ceiling(self):
        self.rejected("p99", default="P", limits={"max_48000": 30_000_000})

    def test_one_stress_spike_at_each_rate(self):
        report = self.rejected("max_48000", max_rate=96000, stress="S")
        self.assertIn("max_96000", report["summary"])
        rows = report["evidence"]["images"]["XLMC_rt_audit"]["routes"]
        self.assertCountEqual([r["sample_rate"] for r in rows], [48000, 48000, 96000, 96000])
        for row in rows:
            injected_ns = 238_000 if row["sample_rate"] == 48000 else 3_600_000
            self.assertGreaterEqual(row["cycles"]["stress"]["cpu_cycles_3ghz"]["max"], injected_ns * 3)

    def test_configurable_cycle_limits(self):
        limits = {"p99": 1, "max_48000": 1, "max_96000": 1}
        report = self.rejected("p99", max_rate=96000, limits=limits)
        for key in limits:
            self.assertIn(key, report["summary"])
        relaxed = self.replay(max_rate=96000, limits=dict.fromkeys(limits, 30_000_000), stress="S")
        self.assertEqual(relaxed["status"], "passed", relaxed["summary"])
        for bad in ({"max_9600": 1}, {"p99": -1}, {"p99": True}):
            with self.subTest(limits=bad), self.assertRaisesRegex(ValueError, "cycle limits"):
                self.replay(limits=bad)


if __name__ == "__main__":
    unittest.main()
