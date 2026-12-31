"""Deterministic route timings; exercise the real audit and isolated worker gates."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

from wsg_sdk import admit


class TestVMReplay(unittest.TestCase):
    def audit(self, *plans, **options):
        route = dict(component="TEST", entry="Run", num_inputs=1, num_outputs=1, packets={"stress": "", "invalid": ""})
        config = dict(mode="rt_audit", routes=[route], elf_path="", preload_path="", **options)
        attempts, hooks = [], 0

        def counts(phase, out, n):
            out[0] = hooks if phase == 2 else 0

        class Replay(admit._Replay):
            def __init__(self, lib, rt, fmt, pre):
                super().__init__(lib, rt, fmt, pre)
                self.plan = plans[len(attempts)]
                attempts.append(fmt)

            def call(self, label, *, signal=None, **kw):
                nonlocal hooks
                if label == "invalid" and "silent" in self.plan:
                    raise RuntimeError("fail-silent violation")
                if label == "stress" and not self.pos:
                    self.pos += 1
                    hooks += "hook" in self.plan
                    return (225_001 if "peak" in self.plan else 225_000), 1000
                cpu = 36_001 if "p99" in self.plan else 36_000
                return cpu, 1250 if signal == "sub" and "slow" in self.plan else 1000

        with tempfile.TemporaryDirectory() as tmp, patch.object(admit, "_Replay", Replay), patch.object(admit.C, "CDLL") as dll:
            cfg = Path(tmp) / "worker.json"
            cfg.write_text(json.dumps(config), encoding="utf-8")
            dll.return_value.sf_rt_get_phase_counts.side_effect = counts
            dll.return_value.sf_rt_tsc_khz.return_value = admit.BASE_KHZ
            result = admit.run_linux_rt_worker(cfg)
        self.assertEqual(len(attempts), len(plans))
        return result

    def test_lifecycle_releases_all_states_even_on_failure(self):
        lib = Mock()
        rt = dict(component="TEST", entry="Run", num_inputs=1, num_outputs=1, states=4, packets={"default": "00"})
        for _ in range(2):
            with self.assertRaisesRegex(RuntimeError, "non-finite"):
                with admit._Replay(lib, rt, 4, None) as replay:
                    replay.call("default", poison=0)
                    replay.call("default", state="other")
            self.assertEqual(lib.Run_Alloc.call_count, lib.Run_Dealloc.call_count)
            self.assertEqual(lib.Run_Alloc.call_args_list[-2:], list(reversed(lib.Run_Dealloc.call_args_list[-2:])))
        self.assertEqual(lib.Run_Dealloc.call_count, 4)

    def test_isolated_peak_replays_fresh_only_once(self):
        result = self.audit("peak", "", "peak", "peak")
        first, second = result["routes"]
        self.assertEqual([first["max_cpu_cycles"], second["max_cpu_cycles"]], [225_000, 225_001])
        for row in (first, second):
            a, b = row["peak_recheck"]
            self.assertEqual(a["max_cpu_cycles"], 225_001)
            self.assertEqual(b["cycles"], row["cycles"])
            self.assertIn("active", a["cycles"])
        self.assertEqual(len(result["errors"]), 1)
        self.assertIn("max_48000", result["errors"][0])

    def test_no_confirmation_on_hardware_or_other_failure(self):
        self.assertTrue(self.audit("peak", "", peak_recheck=False)["errors"])
        for reason in ("physical", "p99", "slow", "silent", "hook"):
            with self.subTest(reason=reason):
                result = self.audit("peak " + reason, "", physical_sgs=reason == "physical")
                self.assertTrue(result["errors"])
                self.assertNotIn("peak_recheck", result["routes"][0])

    def test_hook_counts_survive_routes_and_confirmation(self):
        result = self.audit("hook", "peak", "hook")
        self.assertEqual(result["totals"]["malloc"], 2)
        self.assertTrue(result["routes"][1]["peak_recheck"])
