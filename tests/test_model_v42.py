"""v4.2 registry capabilities and plugin.yaml contracts."""
from itertools import product
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from xml.etree import ElementTree as ET

import yaml

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from wsg_sdk.model import canonical_sha256, load_registry, parse_plugin_project, validate_registry_doc

FIXTURE = ROOT / "tests/ref_plugins/ref_direct"
DIRECT, SIMD, CPU, GPU = "host_cpu_direct", "host_cpu_simd_pool", "acceld_isolated_cpu", "acceld_gpu"
BLOCK = dict(topology="sample_block", backends=[DIRECT], fault_policy="bypass_dry")
STREAM = dict(topology="waveform_stream", backends=[GPU, CPU], fault_policy="mute_smooth",
              delay_samples=192, hop_frames=96, lookahead_frames=48, xfade_margin_frames=16)


class TestRegistryCapabilities(unittest.TestCase):
    def registry(self, caps):
        row = dict(family="SNGN", bundle="OpenWSG Native Gain.bundle", repository="openwsg/wpapi-sdk",
                   guid="7ea7416c-f315-4a16-a18b-e8bb34011d90", components={"Nx1A": "ProcessLevel"},
                   capabilities=caps)
        return dict(schema=1, plugins=[row], retired=[])

    def test_legacy_rejected_and_v42_round_trip(self):
        legacy = dict(sidechain=True, cue_link=True, stateful=True, fixed_sample_rate=48000, async_compute=True)
        with self.assertRaisesRegex(ValueError, "topology"):
            validate_registry_doc(self.registry(legacy))
        doc = self.registry(dict(legacy, topology="causal_window", fault_policy="bypass_dry"))
        doc["plugins"].append(dict(family="RFS0", bundle="StreamOffload.bundle", repository="openwsg/wpapi-sdk",
                                   guid="341aa71e-c705-413b-bcc8-9bef1a94ed40", components={"RFSM": "RunRFS0"},
                                   capabilities=dict(topology="waveform_stream", fault_policy="bypass_dry",
                                                     async_compute=True, stateful=True)))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "registry.json"
            path.write_text(json.dumps(doc), encoding="utf-8")
            self.assertEqual(load_registry(path), ({p["family"]: p for p in doc["plugins"]}, canonical_sha256(doc)))

    def test_marketplace_policy_matrix(self):
        topologies = ("sample_block", "causal_window", "cross_instance_coeff", "waveform_stream")
        for t, policy, flag in product(topologies, ("bypass_dry", "mute_smooth", "hold_safe_coeffs"), (None, False, True)):
            caps = dict(topology=t, fault_policy=policy)
            if flag is not None:
                caps["async_compute"] = flag
            with self.subTest(**caps):
                doc = self.registry(caps)
                if ((policy == "hold_safe_coeffs") != (t == "cross_instance_coeff")
                        or (t == "waveform_stream" and policy != "bypass_dry")):
                    with self.assertRaisesRegex(ValueError, "fault_policy"):
                        validate_registry_doc(doc)
                elif (t == "sample_block" and flag) or (t == "waveform_stream" and not flag):
                    with self.assertRaisesRegex(ValueError, "async_compute"):
                        validate_registry_doc(doc)
                else:
                    self.assertEqual(validate_registry_doc(doc)["plugins"]["SNGN"]["capabilities"], caps)

    def test_malformed_capabilities(self):
        base = dict(topology="causal_window", fault_policy="bypass_dry")
        for caps in ({}, dict(topology="causal_window"), dict(fault_policy="bypass_dry"), dict(base, topology=[]),
                     dict(base, topology="unknown"), dict(base, fault_policy=None), dict(base, fault_policy="restart"),
                     dict(base, unknown=False), dict(base, async_compute=1), dict(base, fixed_sample_rate=True),
                     dict(base, passive_compute=True), dict(base, cue_link=1), dict(base, fixed_sample_rate=192001)):
            with self.subTest(**caps), self.assertRaises(ValueError):
                validate_registry_doc(self.registry(caps))


class TestComputeSchema(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.project = Path(tmp.name)
        self.plugin = self.project / "plugin.yaml"
        self.cfg = yaml.safe_load((FIXTURE / "plugin.yaml").read_text(encoding="utf-8"))

    def parse(self, **changes):
        self.plugin.write_text(yaml.safe_dump({**self.cfg, **changes}), encoding="utf-8")
        return parse_plugin_project(self.project, contents_override=FIXTURE / "Contents")

    def test_optional_contract_and_backend_order(self):
        old = self.parse()
        self.assertIsNone(old["compute"])
        self.assertNotIn("compute", old["processor_contract"])
        stream = self.parse(compute=STREAM)
        self.assertEqual(stream["compute"], STREAM)
        self.assertEqual(stream["processor_contract"]["compute"], STREAM)
        other = self.parse(compute=dict(STREAM, backends=[CPU, GPU]))
        for key in ("processor_contract_sha256", "author_contract_sha256"):
            self.assertNotEqual(old[key], stream[key])
            self.assertNotEqual(stream[key], other[key])

    def test_backend_matrix(self):
        for topology, allowed in (
            ("sample_block", [DIRECT]),
            ("causal_window", [DIRECT, CPU, GPU]),
            ("cross_instance_coeff", [DIRECT, SIMD, CPU, GPU]),
            ("waveform_stream", [CPU, GPU]),
        ):
            base = STREAM if topology == "waveform_stream" else BLOCK
            spec = dict(base, topology=topology)
            if topology == "cross_instance_coeff":
                spec.update(fault_policy="hold_safe_coeffs", delay_samples=0)
            for backend in (DIRECT, SIMD, CPU, GPU):
                with self.subTest(topology=topology, backend=backend):
                    candidate = dict(spec, backends=[backend])
                    if backend in allowed:
                        self.assertEqual(self.parse(compute=candidate)["compute"], candidate)
                    else:
                        with self.assertRaisesRegex(ValueError, "compute.backends"):
                            self.parse(compute=candidate)
                        with self.assertRaisesRegex(ValueError, "compute.backends"):
                            self.parse(compute=dict(spec, backends=allowed + [backend]))

    def test_malformed_compute(self):
        for bad in (None, [], "sample_block", {}, dict(BLOCK, unexpected=True),
                    dict(BLOCK, topology="unknown"), dict(BLOCK, topology=[]),
                    dict(BLOCK, fault_policy="mute"), dict(BLOCK, fault_policy={}),
                    dict(BLOCK, topology="cross_instance_coeff", delay_samples=1)):
            with self.subTest(compute=bad), self.assertRaisesRegex(ValueError, "compute"):
                self.parse(compute=bad)
        for bad in (None, [], DIRECT, [DIRECT, DIRECT], ["fake_gpu"], [{}]):
            with self.subTest(backends=bad), self.assertRaisesRegex(ValueError, "compute.backends"):
                self.parse(compute=dict(BLOCK, backends=bad))
        for key in STREAM:
            with self.subTest(missing=key), self.assertRaisesRegex(ValueError, key):
                self.parse(compute={k: v for k, v in STREAM.items() if k != key})

    def test_waveform_window_boundary(self):
        for delay in (160, 161, 191):
            with self.subTest(delay=delay), self.assertRaisesRegex(ValueError, "F_max"):
                self.parse(compute=dict(STREAM, delay_samples=delay))
        for delay in (192, 193):
            spec = dict(STREAM, delay_samples=delay)
            self.assertEqual(self.parse(compute=spec)["compute"], spec)
        minimal = dict(STREAM, delay_samples=33, hop_frames=1, lookahead_frames=0, xfade_margin_frames=0)
        self.assertEqual(self.parse(compute=minimal)["compute"], minimal)

    def test_invalid_frame_counts(self):
        for key in ("delay_samples", "hop_frames", "lookahead_frames", "xfade_margin_frames"):
            for bad in (None, True, -1, "16", 16.0):
                with self.subTest(key=key, bad=bad), self.assertRaisesRegex(ValueError, key):
                    self.parse(compute={**STREAM, key: bad})
        with self.assertRaisesRegex(ValueError, "hop_frames"):
            self.parse(compute=dict(STREAM, hop_frames=0))

    def test_active_parameter_domain(self):
        active = {"PARAM_GAIN_DB": -12.5}
        self.assertEqual(self.parse(dsp=dict(self.cfg["dsp"], rt_active=active))["rt_active"], active)
        self.assertEqual(self.parse(rt_active=active)["rt_active"], active)
        for bad in (None, [], {"PARAM_UNKNOWN": 1}, *({"PARAM_GAIN_DB": v} for v in (True, "0", -61, 13, float("nan")))):
            with self.subTest(active=bad), self.assertRaisesRegex(ValueError, "rt_active"):
                self.parse(rt_active=bad)
        with self.assertRaisesRegex(ValueError, "rt_active"):
            self.parse(rt_active=active, dsp=dict(self.cfg["dsp"], rt_active=active))

    def test_sync_parameters(self):
        self.assertEqual(self.parse()["sync"], dict(local_monitor_params=[], trigger_params=[]))
        self.assertEqual(self.parse(sync=dict(trigger_params=["PARAM_GAIN_DB"]))["sync"],
                         dict(local_monitor_params=[], trigger_params=[0]))
        for sync in (None, [], {"unknown": []}, {"trigger_params": "PARAM_GAIN_DB"}, {"trigger_params": None},
                     {"local_monitor_params": [1]}, {"trigger_params": [""]}, {"trigger_params": ["param_*"]},
                     {"trigger_params": ["*", "PARAM_MISSING"]},
                     {"local_monitor_params": ["PARAM_GAIN_*"], "trigger_params": ["*_DB"]}):
            with self.subTest(sync=sync), self.assertRaisesRegex(ValueError, "sync"):
                self.parse(sync=sync)

    def test_sync_across_param_pages(self):
        shutil.copytree(FIXTURE.parent / "ref_block", self.project, dirs_exist_ok=True)
        page = self.project / "Contents/Resources/ParamXML/1000.xml"
        first = ET.parse(page).getroot()
        second = ET.Element(first.tag, first.attrib)
        second.extend(first[2:])
        del first[2:]
        ET.ElementTree(first).write(page)
        ET.ElementTree(second).write(page.with_name("1001.xml"))
        cfg = yaml.safe_load(self.plugin.read_text())
        cfg["sync"] = dict(local_monitor_params=["PARAM_OUT", "PARAM_*Q", "PARAM_FREQ"], trigger_params=["PARAM_MOD?"])
        self.plugin.write_text(yaml.safe_dump(cfg))
        self.assertEqual(parse_plugin_project(self.project)["sync"], dict(local_monitor_params=[0, 1, 4], trigger_params=[2]))

    def test_xlav_isa(self):
        for value in ("avx", "avx2"):
            self.parse(dsp=dict(self.cfg["dsp"], xlav_isa=value))
        for value in ("avx512", True, None, []):
            with self.subTest(isa=value), self.assertRaisesRegex(ValueError, "xlav_isa"):
                self.parse(dsp=dict(self.cfg["dsp"], xlav_isa=value))

    def test_cannot_enable_dsp_exceptions(self):
        for value in (True, False, "true", 1):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "unsupported"):
                self.parse(dsp=dict(self.cfg["dsp"], legacy_exceptions=value))

    def test_fourcc_alphanumeric_manifest_traversal_collision_and_version_escape(self):
        import hashlib
        # FourCCs with whitespace, quotes, or punctuation must be rejected.
        for bad_cc in ("A B1", "S;GN", '"BAD', "A/B1", "A\tB1"):
            doc = dict(schema=1, plugins=[dict(family=bad_cc, bundle="Demo.bundle", repository="openwsg/wpapi-sdk",
                       guid="7ea7416c-f315-4a16-a18b-e8bb34011d90", components={"Nx1A": "Run"},
                       capabilities=dict(topology="sample_block", fault_policy="bypass_dry"))], retired=[])
            with self.subTest(fourcc=bad_cc), self.assertRaisesRegex(ValueError, "FourCC"):
                validate_registry_doc(doc)

        # assets_manifest path traversal outside manifest directory or outside repo must fail closed.
        outside = self.project.parent / f"secret_{self.project.name}.bin"
        outside.write_bytes(b"secret")
        self.addCleanup(outside.unlink, missing_ok=True)
        sha = hashlib.sha256(b"secret").hexdigest()
        models_dir = self.project / "models"
        models_dir.mkdir()
        (models_dir / "escape.json").write_text(json.dumps({f"../../{outside.name}": {"bytes": 6, "sha256": sha}}))
        with self.assertRaisesRegex(ValueError, "escapes"):
            self.parse(dsp=dict(self.cfg["dsp"], assets_manifest="models/escape.json"))
        with self.assertRaisesRegex(ValueError, "escapes"):
            self.parse(dsp=dict(self.cfg["dsp"], assets_manifest="../outside_manifest.json"))

        # Colliding sanitized stems (e.g. a/gru-1.bin vs b/gru_1.bin) must fail closed.
        for sub, fname in (("a", "gru-1.bin"), ("b", "gru_1.bin")):
            (models_dir / sub).mkdir()
            (models_dir / sub / fname).write_bytes(b"weights")
        wsha = hashlib.sha256(b"weights").hexdigest()
        (models_dir / "collide.json").write_text(json.dumps({
            "a/gru-1.bin": {"bytes": 7, "sha256": wsha},
            "b/gru_1.bin": {"bytes": 7, "sha256": wsha},
        }))
        with self.assertRaisesRegex(ValueError, "colliding asset key"):
            self.parse(dsp=dict(self.cfg["dsp"], assets_manifest="models/collide.json"))

        # Malformed or preprocessor-injecting plugin versions must be rejected.
        for bad_ver in ('1.0"\n#error injected', "1..2", "", " unknown"):
            with self.subTest(version=bad_ver), self.assertRaisesRegex(ValueError, "version"):
                self.parse(profiles={"release": {"publishable": True, "version": bad_ver}})


if __name__ == "__main__":
    unittest.main()
