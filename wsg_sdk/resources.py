"""V17 XML resource validation and pure C++ data-table `.inc` generation (zero `assert`)."""
from __future__ import annotations

from dataclasses import dataclass
import json, math, re, zipfile
from itertools import accumulate
from pathlib import Path, PurePosixPath
from typing import Any
from xml.etree import ElementTree as ET
import yaml

from . import SDK_ROOT, sha256_bytes

MAX_PARAMETERS = 1024
MAX_ROWS = 128
V17_RESOURCE_DIRS = frozenset(json.loads((SDK_ROOT / "profiles/waves_v17.json").read_text(encoding="utf-8"))["resource_dirs"])
SKIN_EXTENSIONS = frozenset({"", ".xml", ".json", ".png", ".webp", ".svg"})
PNG_MAGIC, CUR_MAGIC, ICO_MAGIC = b"\x89PNG\r\n\x1a\n", b"\x00\x00\x02\x00", b"\x00\x00\x01\x00"
SCALARS = (
    "ProcessFunctionName", "NumInputs", "NumSideChainInputs", "NumOutputs", "MaxSampleRate",
    "ProcessorFamily", "resID", "resType", "Coefs", "States", "MIDIInput",
    "DSPCode", "IdleCodeResID", "IdleDSPCode",
)
NUMERIC_FIELDS = {"NumInputs", "NumSideChainInputs", "NumOutputs", "MaxSampleRate", "States", "Coefs"}
# Declaration order is also the generated ControlStyle enum order.
CONTROL_DIRECTIONS = {
    "Slider": ("horizontal", "vertical"), "RotationKnob": ("horizontal", "vertical"),
    "TextKnob": ("horizontal", "vertical"), "Toggle": ("toggle",),
    "Button": ("toggle", "momentary", "push", "button"),
    "RadioButton": ("toggle", "horizontal", "vertical", "radio"),
    "Popup": ("popup", "toggle", "vertical", "horizontal"),
    "IncDec": ("horizontal", "vertical", "toggle"),
    "TextEntry": ("horizontal", "vertical", "none", "text"),
    "DigitDisplay": ("none", "horizontal", "vertical"), "Marker": ("omni",),
    "VuMeter": ("vertical", "horizontal", "none"), "MultipartVuMeter": ("vertical", "horizontal", "none"),
    "RotationKnobMeter": ("horizontal", "vertical"), "Graph": ("omni", "horizontal", "vertical", "none"),
    "Arc": ("horizontal", "vertical", "arc", "omni"), "Scroller": ("horizontal", "vertical"),
    "PluginSpecific": ("omni", "horizontal", "vertical", "toggle", "none"),
}
CONTROL_STYLES = {k: "knob" if k == "RotationKnob" else k[0].lower() + k[1:] for k in CONTROL_DIRECTIONS}
CONTROL_STYLE_ORDER = tuple(CONTROL_STYLES.values())
READONLY_CLASSES = frozenset({"VuMeter", "MultipartVuMeter"})
STRICT_DUAL_AXIS = frozenset({"Marker"})
OPTIONAL_DUAL_AXIS = frozenset({"Graph", "PluginSpecific"})
STRICT_DISCRETE_CLASSES = frozenset({"Toggle", "RadioButton"})
STRICT_CONTINUOUS_CLASSES = frozenset({"Slider", "RotationKnob", "Marker", "RotationKnobMeter", "Arc"})


class UniqueMap(yaml.SafeLoader):
    def construct_mapping(self, node: Any, deep: bool = False) -> dict[Any, Any]:
        result = super().construct_mapping(node, deep)
        if len(result) != len(node.value):
            raise ValueError("Duplicate YAML mapping key")
        return result


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise ValueError(detail)


def xml_text(node: ET.Element | None) -> str:
    if node is None:
        return ""
    s = (node.text or "").strip()
    return s[1:-1] if len(s) >= 2 and s[0] == s[-1] == "'" else s


def parse_uint(raw: str, label: str) -> int:
    if not re.fullmatch(r"[0-9]+", raw) or len(raw) > 10 or int(raw) > 2147483647:
        raise ValueError(f"Invalid {label}: {raw!r}")
    return int(raw)


def _parse_xml(raw: bytes, name: str) -> ET.Element:
    require(b"<!DOCTYPE" not in raw.upper() and b"\x00" not in raw, f"{name}: unsupported DTD or NUL")
    return ET.fromstring(raw.decode("utf-8-sig"))


def read_xml(path: Path, expected_root: str, *, default: bytes | None = None) -> ET.Element:
    raw = path.read_bytes() if (default is None or path.is_file()) else default
    root = _parse_xml(raw, path.name)
    require(root.tag == expected_root, f"{path.name}: expected root <{expected_root}>, got <{root.tag}>")
    return root


def parse_parameter(node: ET.Element) -> dict[str, Any]:
    ident = node.get("Name", "")

    def check(ok: bool, detail: str) -> None:
        require(ok, f"ParamXML {ident}: {detail}")

    def one(path: str, optional: bool = False) -> ET.Element | None:
        matches = node.findall(path)
        check(len(matches) == 1 or (optional and not matches), f"expected one {path}")
        return matches[0] if matches else None

    def num(txt: str | None, field_name: str) -> float:
        try:
            v = float(txt or "")
        except (ValueError, TypeError):
            raise ValueError(f"ParamXML {ident}: invalid {field_name}") from None
        check(math.isfinite(v), f"nonfinite {field_name}")
        return v

    def field(path: str, default: str | None = None) -> str:
        item = one(path, default is not None)
        return (item.text or "").strip() if item is not None else (default or "")

    check(bool(re.fullmatch(r"PARAM_[A-Z0-9_]+", ident)), "parameter name")
    check(set(node.attrib) == {"Name"}, "unsupported inheritance or array")
    known = {
        "Scale", "InitialValue", "ResetValue", "Label", "Units", "DisplayFunction",
        "DisplayStrings", "IgnoreOnPresetLoad", "LinkGroups",
    }
    check(all(ch.tag in known for ch in node), "unsupported parameter fields")
    label, unit = field("Label"), field("Units", "")
    check(bool(re.fullmatch(r"[A-Za-z0-9_ ./-]{1,31}", label)), "label")
    check(bool(re.fullmatch(r"[a-zA-Z0-9% /.-]{0,12}", unit)), "units")

    ignore_node = one("IgnoreOnPresetLoad", True)
    ignore_preset = False
    if ignore_node is not None:
        check(not ignore_node.attrib and not len(ignore_node), "invalid IgnoreOnPresetLoad")
        itxt = (ignore_node.text or "").strip()
        check(itxt in ("true", "false"), "IgnoreOnPresetLoad must be true or false")
        ignore_preset = itxt == "true"

    groups_node = one("LinkGroups", True)
    link_groups: set[int] = set()
    if groups_node is not None:
        check(not groups_node.attrib, "unsupported LinkGroups attributes")
        for ch in groups_node:
            check(ch.tag == "Group" and set(ch.attrib) == {"ID"} and not len(ch), "invalid LinkGroups/Group")
            gtxt = ch.get("ID", "")
            check(bool(re.fullmatch(r"[1-9][0-9]*", gtxt)) and int(gtxt) <= 32, "invalid Group ID")
            gid = int(gtxt)
            check(gid not in link_groups, "duplicate Group ID")
            link_groups.add(gid)

    scale = one("Scale")
    check(scale is not None and not scale.attrib and len(scale) == 4, "invalid Scale")
    mode = field("Scale/ScaleType")
    lo, hi, res = [num(field("Scale/" + k), k) for k in ("Minimum", "Maximum", "Resolution")]
    check(
        mode in ("linear", "logarithmic", "toggle", "bipolar", "frequency")
        and lo < hi and res > 0 and math.isfinite(hi - lo) and math.isfinite((hi - lo) / res),
        "invalid scale range",
    )
    is_log = mode in ("logarithmic", "frequency")
    if is_log:
        check(lo > 0 and math.isfinite(hi / lo) and math.ceil(lo / res) <= math.floor(hi / res), "invalid log scale")
    if mode == "bipolar":
        check(lo < 0 < hi, "bipolar scale requires Minimum < 0 < Maximum")
    choices = 0
    if mode == "toggle":
        check(lo == 0 and hi.is_integer() and res == hi + 1 and 2 <= res <= 1001, "invalid toggle scale")
        choices = int(res)

    def read_val(key: str, default: float | None = None) -> float:
        item = one(key, default is not None)
        if item is None:
            return float(default or 0.0)
        x = num(item.text, key)
        check(set(item.attrib) == {"Type"} and not len(item), f"unsupported {key}")
        typ = item.get("Type")
        if typ == "state":
            check(0 <= x <= (choices - 1 if choices else 1000), f"{key} state out of range")
            if not choices:
                if is_log:
                    base, x = 0.0, lo * (hi / lo) ** (x * 0.001)
                elif mode == "bipolar":
                    base, x = 0.0, (lo * (1.0 - x / 500.0) if x < 500.0 else hi * ((x - 500.0) / 500.0))
                else:
                    base, x = lo, lo + (hi - lo) * (x * 0.001)
                x = min(hi, max(lo, base + math.floor((x - base) / res + 0.5) * res))
        else:
            check(typ == "RealWorld", f"unsupported {key} type: {typ}")
        check(lo <= x <= hi and (not choices or x.is_integer()), f"invalid {key}")
        return x

    initial = read_val("InitialValue")
    reset = read_val("ResetValue", initial)
    display = field("DisplayFunction", "")
    strings = one("DisplayStrings", True)
    names: list[str] = []
    precision = -1
    if display == "DisplayOnOff":
        check(choices == 2, "DisplayOnOff requires 2 choices")
        names = ["Off", "On"]
    elif display == "DisplayRealWorldString":
        check(bool(choices) and strings is not None and len(strings) == choices, "incomplete DisplayStrings")
        slots: list[str | None] = [None] * choices
        for ch in (strings if strings is not None else ()):
            check(ch.tag == "RealWorld" and set(ch.attrib) == {"Value", "String"} and not len(ch), "invalid RealWorld")
            idx = num(ch.get("Value"), "Value")
            check(idx.is_integer() and 0 <= idx < choices and slots[int(idx)] is None, "invalid RealWorld index")
            txt = ch.get("String", "")
            check(bool(re.fullmatch(r"[A-Za-z0-9_+% ./()-]{1,31}", txt)) and txt == txt.strip() and txt not in slots,
                  "invalid display caption")
            slots[int(idx)] = txt
        names = [s or "" for s in slots]
    elif display:
        check(bool(re.fullmatch(r"DisplayFloat[0-6]", display)), "unsupported DisplayFunction " + display)
        precision = int(display[-1])
    check(strings is None or display == "DisplayRealWorldString", "unexpected DisplayStrings")
    return dict(
        id=ident, scale=mode, resolution=res, choices=choices, reset=reset, display=display,
        precision=precision, captions=names, ignore_on_preset_load=ignore_preset,
        link_groups=sorted(link_groups), values=(label, unit, lo, hi, initial, 1.0 if choices else res),
    )


@dataclass(frozen=True)
class RouteCandidate:
    component: str
    kind: str
    os: str
    order: int
    refs: tuple[str, ...]
    fields: dict[str, Any]
    external: tuple[dict[str, Any], ...]
    conditions: tuple[tuple[str, str], ...]
    unresolved: tuple[str, ...]
    block_affiliation: str = ""

    def check(self, processor: str | None = None) -> RouteCandidate:
        require(not self.unresolved and not self.conditions, f"unresolved/conditional route: {self.unresolved}")
        f = self.fields
        require(bool(f.get("ProcessFunctionName")), "missing ProcessFunctionName")
        require(all(k in f for k in ("NumInputs", "NumOutputs", "NumSideChainInputs")), "incomplete route topology")
        require(f["NumSideChainInputs"] <= f["NumInputs"], "sidechain exceeds NumInputs")
        if processor:
            opts = f.get("CanRunOn", ())
            ok = (
                processor in opts
                or (processor in ("x86", "AVX", "AVX512") and "Anyx86" in opts)
                or (processor == "AVX512" and "AVX" in opts)
            )
            require(ok, f"unsupported processor {processor}")
        return self


class ProcessTable:
    def __init__(self, folder: Path) -> None:
        self.descriptions: dict[str, tuple[str, ET.Element]] = {}
        self.defaults: list[tuple[str, str, tuple[tuple[str, str], ...], ET.Element, str]] = []
        self.matches: list[tuple[str, str, tuple[tuple[str, str], ...], ET.Element, str]] = []
        for layer in ("1000", "1001"):
            root = read_xml(Path(folder) / f"{layer}.xml", "ComponentDefinitions",
                            default=DEFAULT_RESOURCES["ProcessXML/1000.xml"] if layer == "1000" else None)
            for d in root.findall("ProcessCodeDescription"):
                ident = d.get("ID", "").strip()
                require(bool(ident) and ident not in self.descriptions, f"ambiguous ProcessCodeDescription: {ident}")
                self.descriptions[ident] = (layer, d)
            for sub in root.findall("SubComponent"):
                comp = xml_text(sub.find("SubComponentType"))
                require(len(comp) == 4, f"bad SubComponentType: {comp!r}")
                sub_aff = sub.get("BlockAffiliation", "").strip()
                for m in sub.findall("ProcessCodeMatch"):
                    m_aff = m.get("BlockAffiliation", "").strip() or sub_aff
                    for thng in m.findall("thng"):
                        t_aff = thng.get("BlockAffiliation", "").strip() or m_aff
                        cond = tuple(sorted((k, v) for k, v in thng.attrib.items() if k != "BlockAffiliation"))
                        target = self.defaults if comp == "????" else self.matches
                        target.append((comp, xml_text(thng), cond, m, t_aff))

    def candidates(self, platform: str):
        for idx, (comp, kind, cond, m, aff) in enumerate(self.matches):
            refs: list[str] = []
            fields: dict[str, Any] = {}
            external: list[dict[str, Any]] = []
            unresolved: list[str] = []
            conditions = list(cond)
            resolved_aff = aff
            blocks = [(c, t, a) for _, k, c, t, a in self.defaults if k == kind] + [((), m, aff)]
            for flags, block, block_aff in blocks:
                conditions.extend(flags)
                if block_aff:
                    resolved_aff = block_aff
                for ref in block.findall("ProcessCodeDescriptionID"):
                    if ref.get("OS", platform) != platform:
                        continue
                    ident = xml_text(ref)
                    if ident not in self.descriptions:
                        unresolved.append("missing:" + ident)
                        continue
                    layer, desc = self.descriptions[ident]
                    refs.append(layer + ":" + ident + ("!" if ref.get("final") == "yes" else ""))
                    for x in desc:
                        key, val = x.tag, xml_text(x)
                        if key == "ExternalReq":
                            external.append({
                                "description": ident,
                                "space": xml_text(x.find("memSpace")),
                                "size": xml_text(x.find("theSize")),
                                "cyclic": x.find("cyclic") is not None,
                                "access_count": xml_text(x.find("accessCount")),
                            })
                        elif key == "CanRunOn":
                            fields[key] = tuple(xml_text(n) for n in x.findall("ProcessorSpecific"))
                        elif key in SCALARS:
                            if key in NUMERIC_FIELDS or (key == "resID" and val.isdigit()):
                                try:
                                    fields[key] = parse_uint(val, key)
                                except ValueError:
                                    unresolved.append(f"{key}:{val}")
                            else:
                                fields[key] = val
                        else:
                            unresolved.append("unsupported:" + key)
                    if ref.get("final") == "yes":
                        break
            yield RouteCandidate(
                comp, kind, platform, idx, tuple(refs), fields, tuple(external),
                tuple(conditions), tuple(unresolved), resolved_aff,
            )

    def select(self, component: str, kind: str, platform: str, processor: str | None = "x86") -> RouteCandidate:
        choices = [r for r in self.candidates(platform) if (r.component, r.kind) == (component, kind)]
        require(bool(choices), f"ProcessXML: unmatched {component}/{kind}/{platform}")
        if len(choices) > 1 and processor:
            exact = [r for r in choices if not r.unresolved and not r.conditions and processor in r.fields.get("CanRunOn", ())]
            if len(exact) == 1:
                return exact[0].check(processor)
        require(len(choices) == 1, f"ProcessXML: ambiguous {component}/{kind}/{platform}")
        return choices[0].check(processor)


def _allowed_registers(control_type: str, direction: str) -> tuple[str, ...]:
    if control_type == "Marker": return ("MouseHorizontal", "MouseVertical")
    if control_type in ("Toggle", "RadioButton", "IncDec"): return ("MouseDown", "MouseUp")
    if control_type == "RotationKnob": return ("Mouse" + direction.title(),)
    if control_type == "RotationKnobMeter": return ("Mouse" + direction.title(), "None")
    if control_type == "Slider": return ("MouseDown", "None")
    if control_type in READONLY_CLASSES: return ("None",)
    if control_type in ("Button", "Popup"): return ("MouseDown", "MouseUp", "None")
    if control_type == "TextKnob": return ("Mouse" + direction.title(), "MouseDown", "MouseUp", "None")
    if control_type in ("TextEntry", "PluginSpecific"): return ("None", "MouseDown", "MouseUp", "MouseHorizontal", "MouseVertical")
    if control_type == "DigitDisplay": return ("None", "MouseDown", "MouseHorizontal", "MouseVertical")
    if control_type == "Graph":
        return ("MouseHorizontal", "MouseVertical", "None") if direction == "omni" else ("None", "MouseHorizontal", "MouseVertical", "MouseDown")
    if control_type == "Arc":
        return ("Mouse" + direction.title(), "MouseDown", "None") if direction in ("horizontal", "vertical") else ("MouseHorizontal", "MouseVertical", "MouseDown", "None")
    if control_type == "Scroller": return ("MouseDown", "MouseHorizontal", "MouseVertical", "None")
    return ()


def _resolve_action(control_type: str, register_type: str, is_discrete: bool) -> str:
    if register_type == "None": return "absolute"
    if control_type in ("Toggle", "Button", "RadioButton", "Popup", "IncDec"):
        return "release" if register_type == "MouseUp" else "press"
    if register_type == "MouseHorizontal": return "absolute" if control_type in ("Marker", "Graph") else "horizontal"
    if register_type == "MouseVertical": return "absolute" if control_type in ("Marker", "Graph") else "vertical"
    if register_type == "MouseUp": return "release"
    if register_type == "MouseDown" and control_type in ("TextKnob", "TextEntry", "DigitDisplay", "PluginSpecific") and is_discrete:
        return "press"
    return "absolute"


def parse_gui_registry(
    pages: list[ET.Element],
    params: dict[str, Any],
    components: list[str],
    domains: dict[str, Any],
) -> dict[str, Any]:
    indexes = {name: i for i, name in enumerate(params)}
    labels: dict[str, str] = {}
    for key, (label, *_) in params.items():
        require(label not in labels and (label not in indexes or key == label), f"ParamXML: ambiguous label {label}")
        labels[label] = key

    require(0 < len(pages) <= MAX_PARAMETERS, "GUIXML: invalid page count")
    w = h = max_rows = 0
    controls: list[tuple[int, ET.Element]] = []
    for page_idx, gui in enumerate(pages):
        view = gui.find("ViewRect_List/Rect")
        require(view is not None, f"GUIXML page {page_idx}: missing ViewRect_List/Rect")
        dims = (int(view.get("w", "0")), int(view.get("h", "0")))
        require(not page_idx or dims == (w, h), "GUIXML: inconsistent page dimensions")
        w, h = dims
        require(480 <= w <= 4096 and 80 <= h <= 4096, "GUIXML: invalid view bounds")
        rows = gui.find("Control_List")
        require(rows is not None and 0 < len(rows) <= MAX_ROWS, f"GUIXML page {page_idx}: expected 1..128 controls")
        max_rows = max(max_rows, len(rows))
        controls.extend((page_idx, node) for node in rows)

    all_set = set(components)
    views: list[dict[str, Any]] = []
    primary: dict[str, tuple[int, int, int, int]] = {}
    names: set[str] = set()
    visible = []

    for index, (page_idx, node) in enumerate(controls):
        if views and views[-1]["page"] != page_idx:
            visible.clear()
        name = node.get("Name", "")
        where = f"GUIXML/{1000 + page_idx}.xml control {index} ({name})"
        require(
            node.tag == "cCONTROLLER" and bool(re.fullmatch(r"[A-Za-z0-9_ ./-]{1,63}", name))
            and name.strip() == name and name not in names,
            f"{where}: invalid or duplicate control name",
        )
        names.add(name)
        raw_sc = node.get("SubComp", "").strip()
        active_comps = all_set
        if raw_sc not in ("", "*"):
            sc_ids = [pt.strip() for pt in raw_sc.split(",")]
            active_comps = set(sc_ids)
            require(len(sc_ids) == len(active_comps) and active_comps <= all_set, f"{where}: invalid SubComp")

        fields = [node.find(k) for k in ("Class", "Direction", "ParameterList", "ControlRect")]
        require(None not in fields, f"{where}: incomplete controller")
        kind, dir_node, bindings, box = fields
        ctype, direction = kind.get("Type", ""), (dir_node.text or "").strip()
        require(direction in CONTROL_DIRECTIONS.get(ctype, ()), f"{where}: unsupported control/direction")
        is_dual = len(bindings) == 2
        if ctype in STRICT_DUAL_AXIS:
            require(is_dual, f"{where}: Marker requires 2 bindings")
        elif ctype in OPTIONAL_DUAL_AXIS and direction == "omni":
            require(len(bindings) in (1, 2), f"{where}: expected 1 or 2 bindings")
        else:
            require(len(bindings) == 1, f"{where}: expected 1 binding")

        allowed_regs = _allowed_registers(ctype, direction)
        axes: dict[str, str] = {}
        for b in bindings:
            key, rtxt = b.get("Name", ""), b.findtext("RegisterType")
            require(key in indexes and rtxt in allowed_regs, f"{where}: invalid Param binding")
            if rtxt != "None":
                is_disc = bool(domains[key]["choices"])
                if ctype in STRICT_DISCRETE_CLASSES:
                    require(is_disc, f"{where}: discrete control bound to continuous parameter")
                elif ctype in STRICT_CONTINUOUS_CLASSES:
                    require(not is_disc, f"{where}: continuous control bound to toggle parameter")
            require(rtxt not in axes and key not in axes.values(), f"{where}: duplicate axis")
            axes[rtxt] = key

        action_reg = "MouseHorizontal" if is_dual else next(iter(axes))
        key = axes[action_reg]
        x, y, width, height = [int(box.get(k, "0")) for k in "ltwh"]
        require(x >= 5 and width > 10 and x + width <= w - 5 and y >= 35 and height >= 38 and y + height <= h, f"{where}: rect out of bounds")
        rect = (y, x, y + height, x + width)
        for other, comps, (ot, ol, ob, oright) in visible:
            if active_comps & comps:
                require(x > oright + 10 or ol > x + width + 10 or y >= ob or ot >= y + height, f"{where}: overlaps {other}")
        visible.append((name, active_comps, rect))
        if action_reg != "None":
            for tgt in axes.values():
                primary.setdefault(tgt, rect)
        views.append(dict(
            name=name, parameter=key, page=page_idx, index=indexes[key], rect=rect,
            type=ctype, style=CONTROL_STYLES[ctype],
            action=_resolve_action(ctype, action_reg, bool(domains[key]["choices"])),
            register=action_reg, axes=axes,
            vertical=indexes[axes["MouseVertical"]] if is_dual else -1,
            subcomps=[] if active_comps == all_set else sorted(active_comps),
        ))

    require(primary.keys() == params.keys(), f"GUIXML: missing parameter bindings {sorted(params.keys() - primary.keys())}")
    return dict(width=w, height=h, rects=primary, views=views, pages=len(pages), visible_capacity=max_rows)


def emit_registry_inc(model: dict[str, Any]) -> str:
    lines = ["// Generated pure data tables for LV1 control registry."]
    lines.append("struct PresetSet {const char *const *ids; unsigned count;};")
    groups = dict.fromkeys(map(tuple, model["preset_sources"].values()))
    sets = {names: f"presetIds{i}" for i, names in enumerate(groups)}
    for names, ident in sets.items():
        lines.append(f"inline constexpr const char *{ident}[]={{" + ",".join(map(json.dumps, names)) + "};")
    lines.append("inline constexpr PresetSet presetSources(unsigned component){switch(component){")
    for dest, names in model["preset_sources"].items():
        ident = sets[tuple(names)]
        code = int.from_bytes(dest.encode("ascii"), "big")
        lines.append(f"case 0x{code:x}u:return {{{ident},{len(names)}u}};")
    lines.append("default:return {nullptr,0};}}")
    for key, dom in model["domains"].items():
        if dom["captions"]:
            lines.append(f"inline constexpr const char* names_{key}[]={{" + ",".join(map(json.dumps, dom["captions"])) + "};")
    lines.append("inline constexpr Parameter parameters[]={")
    for key, dom in model["domains"].items():
        names_ref = f"names_{key}" if dom["captions"] else "nullptr"
        ignore = "true" if dom.get("ignore_on_preset_load") else "false"
        mask = sum(1 << (g - 1) for g in dom.get("link_groups", ()) if 1 <= g <= 32)
        lines.append(
            f"    {{{json.dumps(key)},Scale::{dom['scale']},{dom['choices']},{json.dumps(dom['reset'])},"
            f"{names_ref},{dom['precision']},{ignore},0x{mask:x}u}},"
        )
    lines.append("};")
    lines.append("enum class ControlStyle : unsigned char {" + ",".join(CONTROL_STYLE_ORDER) + "};")
    lines.append("struct ViewFilter {const unsigned *components; unsigned count;};")
    subcomp_sets: dict[tuple[str, ...], str] = {}
    bindings, styles, filters = [], [], []
    counts = [0] * model["pages"]
    for v in model["views"]:
        counts[v["page"]] += 1
        sc = tuple(v.get("subcomps") or ())
        if sc and sc not in subcomp_sets:
            ident = f"viewSubComps{len(subcomp_sets)}"
            subcomp_sets[sc] = ident
            codes = ",".join(f"0x{int.from_bytes(c.encode('ascii'), 'big'):x}u" for c in sc)
            lines.append(f"inline constexpr unsigned {ident}[]={{{codes}}};")
        rect = ",".join(map(str, v["rect"]))
        ro = "true" if v["register"] == "None" else "false"
        bindings.append(f"    {{{json.dumps(v['name'])},{v['index']},{v['vertical']},{v['page']},{{{rect}}},{ro},Action::{v['action']}}},")
        styles.append(f"    ControlStyle::{v['style']},")
        filters.append(f"    {{{subcomp_sets.get(sc, 'nullptr')},{len(sc)}u}},")
    for table, rows in (("Binding views", bindings), ("ControlStyle viewStyles", styles), ("ViewFilter viewFilters", filters)):
        lines.extend([f"inline constexpr {table}[]={{", *rows, "};"])
    offsets = accumulate(counts, initial=0)
    lines += [
        f"inline constexpr int pages={model['pages']};",
        "inline constexpr unsigned offsets[]={" + ",".join(map(str, offsets)) + "};",
        "static_assert(offsets[pages]==std::size(views) && std::size(viewStyles)==std::size(views) && std::size(viewFilters)==std::size(views) && std::size(parameters)<=SFWP_PARAMS);",
        "inline constexpr bool viewVisibleForComponent(unsigned row,unsigned component) noexcept {",
        "    if(row>=std::size(viewFilters))return false;",
        "    const auto &f=viewFilters[row];",
        "    if(!f.count || !f.components || !component)return true;",
        "    for(unsigned k=0;k<f.count;++k)if(f.components[k]==component)return true;",
        "    return false;}",
        "inline constexpr ControlStyle viewStyleFor(int param,int vert,const SfRect &rect,unsigned component=0u) noexcept {",
        "    for(unsigned row=0;row<std::size(views);++row){",
        "        if(!viewVisibleForComponent(row,component))continue;",
        "        const auto &b=views[row];",
        "        if(b.parameter==param && b.vertical==vert && b.rect.top==rect.top && b.rect.left==rect.left && b.rect.bottom==rect.bottom && b.rect.right==rect.right)return viewStyles[row];}",
        "    return ControlStyle::slider;}",
    ]
    return "\n".join(lines) + "\n"


# Canonical Waves V17 default resources synthesized when omitted from plugin source.
DEFAULT_RESOURCES: dict[str, bytes] = {
    "ProcessXML/1000.xml": (
        "<?xml version='1.0' encoding='utf-8'?>\n<ComponentDefinitions>\n  <SubComponent>\n"
        "    <SubComponentType>'????'</SubComponentType>\n    <ProcessCodeMatch>\n      <thng>'raPI'</thng>\n"
        "      <thng>'nsPI'</thng>\n      <ProcessCodeDescriptionID OS=\"Win\">sf_x86</ProcessCodeDescriptionID>\n"
        "      <ProcessCodeDescriptionID OS=\"Linux\">sf_x86</ProcessCodeDescriptionID>\n    </ProcessCodeMatch>\n"
        "  </SubComponent>\n  <ProcessCodeDescription ID=\"sf_x86\">\n    <resID>ResBase</resID>\n"
        "    <ProcessorFamily>x86</ProcessorFamily>\n    <CanRunOn>\n      <ProcessorSpecific>Anyx86</ProcessorSpecific>\n"
        "    </CanRunOn>\n  </ProcessCodeDescription>\n</ComponentDefinitions>\n"
    ).encode("utf-8"),
    "DAEFlags/1000.xml": (
        "<?xml version='1.0' encoding='utf-8'?>\n<DAEFlags>\n  <SubComponent>\n"
        "    <DAECategory>ePlugInCategory_Effect</DAECategory>\n  </SubComponent>\n</DAEFlags>\n"
    ).encode("utf-8"),
    "resource_config.yaml": (
        "Extensions:\n    Affiliations: .txt\n    PNG_: .png\n    InfoXML: .xml\n    AlgXML: .xml\n"
        "    ParamXML: .xml\n    ProcessXML: .xml\n    DAEFlags: .xml\n    GUIXML: .xml\n    Presets: .xml\n"
        "Redirection:\n    InfoXML/1000.xml: ../../Info.xml\n"
    ).encode("utf-8"),
    "extensions.txt": (
        "Affiliations .txt\nAlgXML .xml\nDAEFlags .xml\nGUIXML .xml\nParamXML .xml\n"
        "PNG_ .png\nPresets .xml\nProcessXML .xml\nInfoXML .xml\n"
    ).encode("utf-8"),
}

# Registration order is preserved in both sidecars. First extension is the mixed-folder default.
_EXTENSIONS = {
    "PageTable": (".xml",), "ToolbarXML": (".xml",), "AnimationXML": (".xml", ".json"),
    "ScanFilter": (".xml", ".yaml", ".txt"), "MVS3": (".xml", ".json"), "Crsr": (".cur",),
    "PNG_2": (".png", ".webp"), "Skin": (".xml", ".json"),
}


def registration(resources: Path) -> tuple[dict[str, Any], dict[str, bytes]]:
    cfg_path, ext_path = resources / "resource_config.yaml", resources / "extensions.txt"
    cfg_missing, ext_missing = not cfg_path.is_file(), not ext_path.is_file()
    cfg_raw = DEFAULT_RESOURCES[cfg_path.name] if cfg_missing else cfg_path.read_bytes()
    cfg = yaml.load(cfg_raw.decode("utf-8-sig"), Loader=UniqueMap)
    additions: dict[str, bytes] = {rel: data for rel, data in DEFAULT_RESOURCES.items()
                                   if "/" in rel and not (resources / rel).is_file()}
    ext = cfg["Extensions"]
    original = ext.copy()
    ext_raw = original_raw = DEFAULT_RESOURCES[ext_path.name] if ext_missing else ext_path.read_bytes()
    rows = [ln.split() for ln in ext_raw.decode("utf-8-sig").splitlines()]
    for folder, allowed in _EXTENSIONS.items():
        path = resources / folder
        if not path.exists():
            continue
        default = allowed[0]
        if len(allowed) > 1:
            suffixes = {p.suffix.lower() for p in path.iterdir() if p.is_file()}
            if folder == "Skin" and ".xml" not in suffixes:
                if suffixes != {".json"}:
                    continue
                allowed = (".json",)
            if folder == "PNG_2" and suffixes and ".png" not in suffixes:
                default = ".webp"
            elif len(suffixes) == 1 and suffixes.issubset(allowed):
                default, = suffixes
        chosen = ext.setdefault(folder, default)
        require(chosen in allowed, f"{folder}: conflicting resource_config.yaml")
        matched = [r for r in rows if r and r[0] == folder]
        if not matched:
            ext_raw += (b"\n" if ext_raw and not ext_raw.endswith(b"\n") else b"") + f"{folder} {chosen}\n".encode("ascii")
        else:
            require(matched == [[folder, chosen]], f"{folder}: conflicting extensions.txt")
    if ext != original:
        additions[cfg_path.name] = yaml.safe_dump(cfg, sort_keys=False).encode("utf-8")
    elif cfg_missing:
        additions[cfg_path.name] = cfg_raw
    if ext_raw != original_raw or ext_missing:
        additions[ext_path.name] = ext_raw
    return cfg, additions


def validate_v17_resources(contents: Path) -> dict[str, Any]:
    resources = contents / "Resources"
    tier2: list[dict[str, Any]] = []
    toolbar = None
    tb = resources / "ToolbarXML/1001.xml"
    if tb.is_file():
        raw = tb.read_bytes()
        toolbar = {"resource": 1001, "root": _parse_xml(raw, tb.name).tag, "sha256": sha256_bytes(raw)}

    for folder, exts in (("PNG_2", {".png", ".webp"}), ("Skin", SKIN_EXTENSIONS), ("WindowIcon", {"", ".ico", ".png", ".icns"}), ("Crsr", {".cur"})):
        d = resources / folder
        if not d.is_dir(): continue
        for f in sorted(d.rglob("*")):
            if not f.is_file(): continue
            raw = f.read_bytes()
            require(len(raw) > 0 and f.suffix.lower() in exts, f"{folder}/{f.name}: invalid V17 resource")
            rel = f.relative_to(resources).as_posix()
            fmt = "png" if raw[:8] == PNG_MAGIC else "ico" if raw[:4] == ICO_MAGIC else "cur" if raw[:4] == CUR_MAGIC else (f.suffix.lower().lstrip(".") or "raw")
            is_2x = folder == "PNG_2" or "_2x" in f.stem.lower() or "@2x" in f.stem.lower()
            tier2.append(dict(name=rel, source="Resources/" + rel, format=fmt, scale=2 if is_2x else 1, sha256=sha256_bytes(raw)))

    for arc_name in ("PNG_.zip", "Webp.zip"):
        for cand in (contents / arc_name, resources / arc_name):
            if not cand.is_file(): continue
            with zipfile.ZipFile(cand, "r") as zf:
                for info in zf.infolist():
                    if info.is_dir(): continue
                    px = PurePosixPath(info.filename)
                    require(".." not in px.parts and info.file_size > 0, f"{arc_name}: invalid member {info.filename}")
                    tier2.append(dict(name=info.filename, source=cand.relative_to(contents).as_posix(),
                                      format=px.suffix.lower().lstrip("."), scale=2 if "PNG_2" in px.parts else 1,
                                      sha256=sha256_bytes(zf.read(info))))

    by_name = {}
    for item in sorted(tier2, key=lambda x: (x["name"], x["source"])):
        by_name.setdefault(item["name"], item)
    return dict(toolbar=toolbar, tier2_assets=list(by_name.values()))


def parse_page_tables(resources: Path, components: list[str], panel: dict[str, Any]) -> dict[str, Any]:
    folder = resources / "PageTable"
    if not folder.is_dir():
        return {}
    files = {p.name for p in folder.iterdir() if p.is_file()}
    require(bool(files) and files <= {"1000.xml", "1001.xml", "3950.xml"}, f"PageTable: unexpected files {sorted(files)}")
    result: dict[str, Any] = {}
    for name in sorted(files):
        raw = (folder / name).read_bytes()
        require(raw, f"PageTable/{name}: invalid XML")
        _parse_xml(raw, f"PageTable/{name}")
        result[Path(name).stem] = {"sha256": sha256_bytes(raw), "bytes": len(raw)}
    return result


def emit_tier2_assets_inc(assets: list[dict[str, Any]]) -> str:
    q = json.dumps
    rows = [f"    {{{q(a['name'])},{q(a['source'])},{q(a['format'])},{int(a['scale'])}u}}" for a in assets]
    body = ",\n".join(rows) if rows else '    {"","","",0u}'
    return (
        "#pragma once\n"
        "#ifndef SFWP_TIER2_ASSETS\n#define SFWP_TIER2_ASSETS 1\n#endif\n"
        "namespace sfproject {\n"
        "struct Tier2Asset { const char *name; const char *source; const char *format; unsigned scale; };\n"
        f"inline constexpr unsigned tier2AssetCount={len(assets)}u;\n"
        f"inline constexpr Tier2Asset tier2Assets[]={{\n{body}\n}};\n"
        "inline bool hasTier2Asset(const char *name) noexcept {\n"
        "    if(!name || !*name)return false;\n"
        "    for(unsigned i=0;i<tier2AssetCount;++i){\n"
        "        const char *a=tier2Assets[i].name,*b=name;\n"
        "        while(*a && *a==*b){++a;++b;}\n"
        "        if(*a=='\\0' && *b=='\\0')return true;\n"
        "    }\n"
        "    return false;\n"
        "}\n}\n"
    )


def emit_sfwp_tier2_assets_inc(assets: list[dict[str, Any]]) -> str:
    rows = [f"    {json.dumps(a['name'])}" for a in assets]
    body = ",\n".join(rows) if rows else "    nullptr"
    return f"inline constexpr const char *kAllowedNamedAssets[]={{\n{body}\n}};\n"
