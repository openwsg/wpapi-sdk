"""End-to-end counter ABI and timer checks under the real Linux loader."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from wsg_sdk.admit import RT_HOOK_NAMES


class TestPreload(unittest.TestCase):
    def test_native_callback_timing_mxcsr_and_all_hooks(self):
        with tempfile.TemporaryDirectory(prefix="rt-hooks-") as td:
            probe = Path(td) / "rt_preload.so"
            test = Path(td) / "probe"
            flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-pthread"]
            subprocess.run([os.getenv("WSG_LINUX_CC", "gcc"), "-std=c11", *flags, "-shared", "-fPIC",
                            ROOT / "wsg_sdk/probes/rt_preload.c", "-ldl", "-o", probe], cwd=td, check=True)
            subprocess.run([os.getenv("WSG_LINUX_CXX", "g++"), "-std=c++17", *flags, "-fno-builtin",
                            ROOT / "tests/linux_rt/hooks_v42.cpp", probe, "-o", test], cwd=td, check=True)
            result = subprocess.run([test], env={**os.environ, "LD_PRELOAD": str(probe)},
                                    cwd=td, check=True, text=True, stdout=subprocess.PIPE, timeout=15)
        rows = {}
        for line in result.stdout.splitlines():
            name, *counts = line.split()
            self.assertEqual(len(counts), len(RT_HOOK_NAMES))
            rows[name] = dict(zip(RT_HOOK_NAMES, map(int, counts)))
        self.assertCountEqual(rows, RT_HOOK_NAMES)
        for name, counts in rows.items():
            self.assertGreater(counts[name], 0, f"missed {name}: {counts}")
            self.assertEqual(counts["sched_yield"], int(name == "sched_yield"), name)
        self.assertEqual(rows["pthread_cond_wait"]["pthread_mutex_lock"], 0)


if __name__ == "__main__":
    unittest.main()
