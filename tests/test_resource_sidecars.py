"""V17 sidecar compatibility and the resource hashes consumed by generated tables."""
import hashlib
from pathlib import Path
import tempfile
import unittest
import zipfile

from wsg_sdk.resources import DEFAULT_RESOURCES, ProcessTable, registration, validate_v17_resources


class ResourceSidecars(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.resources = Path(temp.name) / "Resources"

    def resource(self, name, data):
        path = self.resources / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def test_sidecars_agree_and_are_idempotent(self):
        self.resource("resource_config.yaml", b"Extensions: {GUIXML: .xml}\n")
        self.resource("extensions.txt", b"GUIXML .xml")
        self.resource("Skin/1000.json", b"{}")
        self.resource("PNG_2/1000.webp", b"image")
        self.resource("AnimationXML/1000.json", b"{}")
        self.resource("AnimationXML/1001.xml", b"<animation/>")
        cfg, additions = registration(self.resources)
        self.assertEqual(additions["extensions.txt"], b"GUIXML .xml\nAnimationXML .xml\nPNG_2 .webp\nSkin .json\n")
        for name, data in additions.items():
            self.resource(name, data)
        self.assertEqual(registration(self.resources), (cfg, {}))
        self.resource("extensions.txt", additions["extensions.txt"] + b"Skin .json\n")
        with self.assertRaisesRegex(ValueError, "conflicting extensions.txt"):
            registration(self.resources)
        self.resource("resource_config.yaml", b"Extensions: {Skin: .xml}\n")
        with self.assertRaisesRegex(ValueError, "conflicting resource_config"):
            registration(self.resources)

    def test_toolbar_hash_and_asset_source_precedence(self):
        raw = b"\xef\xbb\xbf<Toolbar/>\n"
        toolbar = self.resource("ToolbarXML/1001.xml", raw)
        self.resource("PNG_2/demo.png", b"loose")
        contents = self.resources.parent
        with zipfile.ZipFile(contents / "PNG_.zip", "w") as archive:
            archive.writestr("PNG_2/demo.png", b"archive")
        data = validate_v17_resources(contents)
        self.assertEqual(data["toolbar"], dict(resource=1001, root="Toolbar", sha256=hashlib.sha256(raw).hexdigest()))
        asset, = data["tier2_assets"]
        self.assertEqual((asset["source"], asset["sha256"]), ("PNG_.zip", hashlib.sha256(b"archive").hexdigest()))
        for invalid in (b"<!DOCTYPE Toolbar><Toolbar/>", b"<Toolbar>\0</Toolbar>"):
            toolbar.write_bytes(invalid)
            with self.assertRaisesRegex(ValueError, "unsupported DTD or NUL"):
                validate_v17_resources(contents)

    def test_default_waves_resource_synthesis_and_overrides(self):
        self.resources.mkdir(parents=True, exist_ok=True)
        cfg, additions = registration(self.resources)
        self.assertEqual(set(additions), set(DEFAULT_RESOURCES))
        self.assertEqual(additions, DEFAULT_RESOURCES)
        self.assertEqual(list(self.resources.rglob("*")), [])
        for rel, data in additions.items():
            self.resource(rel, data)
        self.assertEqual(registration(self.resources), (cfg, {}))

        # Custom overrides take precedence over synthesized defaults.
        custom_dae = b"<?xml version='1.0' encoding='utf-8'?>\n<DAEFlags><SubComponent><DAECategory>ePlugInCategory_EQ</DAECategory></SubComponent></DAEFlags>\n"
        self.resource("DAEFlags/1000.xml", custom_dae)
        (self.resources / "ProcessXML/1000.xml").unlink()
        _, partial = registration(self.resources)
        self.assertEqual(set(partial), {"ProcessXML/1000.xml"})
        self.assertEqual((self.resources / "DAEFlags/1000.xml").read_bytes(), custom_dae)

        # ProcessTable synthesizes 1000.xml in memory when omitted.
        self.resource(
            "ProcessXML/1001.xml",
            b"<ComponentDefinitions><SubComponent><SubComponentType>'TEST'</SubComponentType>"
            b"<ProcessCodeMatch><thng>'raPI'</thng><ProcessCodeDescriptionID>d1</ProcessCodeDescriptionID></ProcessCodeMatch>"
            b"</SubComponent><ProcessCodeDescription ID='d1'><ProcessFunctionName>Fn</ProcessFunctionName>"
            b"<NumInputs>1</NumInputs><NumSideChainInputs>0</NumSideChainInputs><NumOutputs>1</NumOutputs>"
            b"</ProcessCodeDescription></ComponentDefinitions>\n",
        )
        rt = ProcessTable(self.resources / "ProcessXML").select("TEST", "raPI", "Linux", "x86")
        self.assertEqual(rt.fields["ProcessorFamily"], "x86")
        self.assertFalse((self.resources / "ProcessXML/1000.xml").exists())
