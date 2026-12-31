"""WavesLib targets are selected independently of plugin versions and the server ABI."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from wsg_sdk import build, model

SOURCE = ROOT / "tests/ref_plugins/ref_direct"
INFO = SOURCE / "Contents/Info.xml"


class WavesProfiles(unittest.TestCase):
    def test_reject_older_targets_before_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "release"
            for target in ("16.9.0", "17.0.99", "17.1.41"):
                with self.subTest(target=target):
                    proc = subprocess.run([sys.executable, "-O", "-B", "-m", "wsg_sdk", "build", str(SOURCE),
                                           "--out", str(out), "--waveslib", target],
                                          cwd=ROOT, text=True, capture_output=True, timeout=10)
                    self.assertNotEqual(proc.returncode, 0)
                    self.assertIn("below minimum 17.1.42", proc.stderr)
                    self.assertFalse(out.exists())

    def test_fail_closed_for_unknown_malformed_or_inconsistent_dependencies(self):
        for target in ("17.1", "17.1.042", "17.1.42.50", "17.1.42 ", "17.1.43"):
            with self.subTest(target=target), self.assertRaises(ValueError):
                model.waveslib_profile(target)
        for field, value in (("Versions/APIVersion", "104.0"), ("Versions/WavesLibExternalVersion", "17.1.41.50"),
                             ("DynamicPluginLibName", "WavesLib1_17.2.149.dll")):
            info = ET.parse(INFO).getroot()
            info.find(field).text = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                model.waves_dependency(info, "17.2.149")
        info = ET.parse(INFO).getroot()
        model.waves_dependency(info, "17.2.149")
        with self.assertRaisesRegex(ValueError, "downgrade"):
            model.waves_dependency(info, "17.1.42")

    def test_verified_abi_rows(self):
        project = model.parse_plugin_project(SOURCE)
        self.assertEqual(project["dependency"], "17.1.42")
        for target, gs, api, internal, build_number in (
            ("17.1.42", "wvGS", "103.0", "109.0", 50),
            ("17.2.149", "wvWavesV17_2_149_GS", "104.0", "110.0", 172),
            ("17.3.38", "wvGS", "105.0", "111.0", 123),
            ("17.3.50", "wvGS", "105.0", "111.0", 135),
            ("17.4.67", "wvWavesV17_4_67_GS", "106.0", "112.0", 154),
        ):
            with self.subTest(target=target):
                info = ET.parse(INFO).getroot()
                version = info.findtext("Versions/PluginExternalVersion")
                model.waves_dependency(info, target)
                self.assertEqual(model.waves_dependency(info), target)
                self.assertEqual(info.findtext("Versions/PluginExternalVersion"), version)
                self.assertEqual(info.findtext("Versions/APIVersion"), api)
                self.assertEqual(info.findtext("Versions/InternalVersion"), internal)
                self.assertEqual(info.findtext("Versions/WavesLibExternalVersion"), f"{target}.{build_number}")
                self.assertEqual(info.findtext("DynamicPluginLibName"),
                                 f"WavesLib1_{target}.framework/Versions/A/WavesLib1_{target}.dll")
                profile, *_ = build._emit_profile_and_desc(dict(project, dependency=target))
                self.assertIn(f'#define SF_TAG "wvWavesV{target.replace(".", "_")}"', profile)
                self.assertIn(f'#define SF_GS_TAG "{gs}"', profile)
                self.assertIn(f'#define SF_PROFILE_DLL "WavesLib1_{target}.dll"', profile)
                exports = build.expected_control_exports(target)
                self.assertEqual(len(exports), 105)
                self.assertIn("WP_PluginAPI3", exports)

    def test_new_row_needs_no_plugin_changes_or_server_abi_assumptions(self):
        row = dict(dll_name="WavesLib1_18.0.0.dll", cpp_ns_tag="wvWavesV18_0_0", gs_ns_tag="wvGS",
                   info_schema="901.0", gui_schema="902.0", full_build_ver="18.0.0.1",
                   export_profile="ordinary_wp", add=["WP_NewHook"])
        with patch.dict(model.WAVES_PROFILES, {"18.0.0": row}):
            info = ET.parse(INFO).getroot()
            model.waves_dependency(info, "18.0.0")
            self.assertEqual(model.waves_dependency(info), "18.0.0")
            self.assertEqual(build.expected_control_exports("18.0.0"), build.expected_control_exports() | {"WP_NewHook"})
            self.assertEqual(model.compatibility("18.0.0")["sgs_abi"], "sg17")
            project = model.parse_plugin_project(SOURCE)
            profile, *_ = build._emit_profile_and_desc(dict(project, dependency="18.0.0"))
            self.assertIn("#define SF_RETURN_MEMOBJ 0", profile)

    def test_v18_platform_profile_decouples_sgs_abi_and_glibc(self):
        v18_plat = dict(model.PLATFORM_PROFILES["waves_v17"], platform_id="waves_v18", sgs_abi="sg18",
                        server_glibc_max=[2, 34])
        row = dict(dll_name="WavesLib1_18.0.0.dll", cpp_ns_tag="wvWavesV18_0_0", gs_ns_tag="wvGS",
                   info_schema="901.0", gui_schema="902.0", full_build_ver="18.0.0.1",
                   export_profile="ordinary_wp", platform_profile="waves_v18")
        with patch.dict(model.PLATFORM_PROFILES, {"waves_v18": v18_plat}), \
             patch.dict(model.WAVES_PROFILES, {"18.0.0": row}):
            self.assertEqual(model.compatibility("18.0.0")["sgs_abi"], "sg18")
            self.assertEqual(tuple(model.platform_profile("18.0.0")["server_glibc_max"]), (2, 34))
