"""Build the proxy transaction and DMA paths with an in-process V17 callback."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from wsg_sdk.build import _emit_profile_and_desc
from wsg_sdk.model import parse_plugin_project

ROOT = Path(__file__).resolve().parents[1]


class ControlTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        folder = Path(temp.name)
        block = ROOT / "tests/ref_plugins/ref_block"
        model = parse_plugin_project(block)
        profile, desc, _, _ = _emit_profile_and_desc(model)
        for name, content in (("profile", profile), ("plugin_desc", desc), ("registry", model["registry_inc"])):
            (folder / f"{name}.inc").write_text(content, encoding="ascii")
        src = ROOT / "tests/linux_rt/control"
        cls.probe = folder / "probe"
        flags = ["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-ffunction-sections", "-fdata-sections",
                 "-Wl,--gc-sections", "-DSFWP_BLOCK_EFFECT", "-DSFWP_PROXY", "-I", folder, "-I", src,
                 "-I", ROOT / "include", "-I", ROOT / "runtime/control", ROOT / "tests/test_control_quality.cpp"]
        cls.single = folder / "single"
        subprocess.run([*flags, "-o", cls.probe], cwd=folder, check=True)
        subprocess.run([*flags, "-DSINGLE_LOCK", "-o", cls.single], cwd=folder, check=True)
        cls.edge = folder / "edge"
        edge_flags = ["-std=c++20" if f == "-std=c++17" else f for f in flags[:-1]] + ["-pthread", ROOT / "tests/linux_rt/test_control_edge.cpp"]
        subprocess.run([*edge_flags, "-o", cls.edge], cwd=folder, check=True)

    def test_live_lock(self):
        subprocess.run([self.probe, "lock"], check=True, timeout=10)

    def test_host_payload_validation_and_atomic_recall(self):
        subprocess.run([self.probe, "payloads"], check=True, timeout=10)

    def test_live_lock_single_index_and_trigger(self):
        subprocess.run([self.single, "lock"], check=True, timeout=10)

    def test_c01_reentrant_submit_and_release(self):
        subprocess.run([self.probe, "reentry"], check=True, timeout=10)

    def test_m01_m02_relocation_and_wsgc(self):
        subprocess.run([self.probe, "telemetry"], check=True, timeout=10)

    def test_s51_control_edge_cases(self):
        subprocess.run([self.edge], check=True, timeout=15)
