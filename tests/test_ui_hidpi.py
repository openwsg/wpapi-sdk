"""Multi-TU regression tests for 4-Layer HiDPI UI, validator fallback, input normalization, and ODR."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from wsg_sdk.build import _emit_profile_and_desc
from wsg_sdk.model import parse_plugin_project

ROOT = Path(__file__).resolve().parents[1]

CUSTOM_PROJECT_VIEW = """#pragma once
#include <stdexcept>
struct ProjectView {
    static constexpr unsigned refreshHz = 80;
    unsigned char heavyPadding[8192]{};
    bool throwOnPaint = false;
    bool emit9000VertexStrip = false;
    bool soloHeld = false;
    bool learn = false;
    int refreshCount = 0;
    int detachCount = 0;
    int lastDownClicks = 0;
    float lastX = 0.f, lastY = 0.f;
    float upX = 0.f, upY = 0.f;
    float hoverX = 0.f, hoverY = 0.f;
    void detach() noexcept {
        soloHeld = false;
        ++detachCount;
    }
};
extern "C" inline int sfwpLearnControl(void *, int, int) { return 0; }
"""

CUSTOM_PROJECT_PANEL = """#pragma once
namespace project {
inline void refresh(sfproxy::Slot &s, const SfParams &) {
    ++s.native->view.refreshCount;
}
inline void paint(const sfpanel::Panel &panel, const SfParams &, sfproxy::Slot &slot) {
    auto &v = slot.native->view;
    if (v.throwOnPaint) throw std::runtime_error("simulated paint overflow");
    panel.box(0, 0, 480, 320, 0x12161fu);
    if (v.emit9000VertexStrip) {
        std::vector<float> xy(9000u * 2u);
        for (unsigned i = 0; i < 9000u; ++i) {
            xy[2u * i] = float(i % 460u) + 10.f;
            xy[2u * i + 1u] = (i & 1u) ? 200.f : 120.f;
        }
        panel.strip(xy.data(), 9000u, 0x8053e2bdu);
    }
    panel.drawText(16.f, 12.f, 200.f, 24.f, "Pro-Q 4 HiDPI", 14.f, 0, 0xffffffffu);
}
inline int pointer(sfproxy::Control &c, double x, double y, int phase) {
    auto &n = *c.slot->native;
    auto &v = n.view;
    v.lastX = float(x);
    v.lastY = float(y);
    if (phase == 0) {
        n.drag = 0;
        v.soloHeld = true;
    } else if (phase == 2) {
        v.soloHeld = false;
        v.upX = float(x);
        v.upY = float(y);
    }
    return SF_OK;
}
inline int pointerEx(sfproxy::Control &c, float x, float y, int phase, const sfbridge::EventDetails &d) {
    auto &v = c.slot->native->view;
    if (phase == 3) {
        v.hoverX = x;
        v.hoverY = y;
        return SF_OK;
    }
    if (phase == 0) {
        v.lastDownClicks = d.hasClickCount ? d.clickCount : 1;
    }
    return pointer(c, double(x), double(y), phase);
}
inline int wheel(sfproxy::Control &, double, double, int) { return SF_OK; }
} // namespace project
"""

SIZE_PROBE_TU = """#include "proxy_view_state.hpp"
std::size_t uiTuNativeSize() noexcept {
    return sizeof(sfbridge::Native);
}
"""

LAB_BRIDGE_TU = """#include "sfwp/lab.h"
#include "sfwp/control_registry.hpp"
#include "proxy_internal.hpp"
#include "proxy_view_state.hpp"

using sfproxy::Control;
using sfproxy::Slot;
#include "proxy_ui.inc"

API WP_CreateGUI(void *key) {
    return sfproxy::withSlot(key, [](Slot &s) -> int { return s.api().WP_CreateGUI(&s.h); });
}
API WP_InitGUI(void *key, bool flag) {
    return sfproxy::withSlot(key, [flag](Slot &s) -> int { return s.api().WP_InitGUI(&s.h, flag); });
}
API WP_SetProcessActive(void *key, bool on) {
    return sfproxy::withSlot(key, [on](Slot &s) -> int { return s.api().WP_SetProcessActive(&s.h, on); });
}
API WP_GetPluginInfo_double(void *key, uint32_t, double *out, int64_t i) {
    return sfproxy::withSlot(key, [out, i](Slot &s) -> int {
        const auto &p = s.api().descriptor->params[i];
        *out = sfwp::controls::snap(p, unsigned(i), s.physical(int(i), *out));
        return SF_OK;
    });
}
API WP_DoIdleAlg(void *key) {
    const int rc = WP_MetersReadFromDSP(key);
    return sfproxy::withControl(key, [rc](Control &guard, Slot &s) -> int {
        const auto &hooks = sfpanel::customHooks();
        if (hooks.refresh) {
            SfParams params{};
            if (!s.api().WP_UpdateAlgBuf(&s.h, &params) && params.count == s.api().descriptor->count) {
                try { hooks.refresh(s, params); } catch (...) {}
            }
        }
        sfproxy::flushDirtyCoefs(guard);
        return rc;
    });
}
API WP_SetPluginValueBinary(void *key, const char *name, const void *data, uint64_t bytes) {
    return sfproxy::withControl(key, [name, data, bytes](Control &, Slot &s) -> int {
        if (!name || !data || bytes != sizeof(double)) return SF_INVALID;
        double val = 0.0;
        std::memcpy(&val, data, sizeof(val));
        auto &dpi = s.native->dpiState;
        const float fval = sfwp::gui::ViewportTransform::sanitizeScale(static_cast<float>(val));
        if (!std::strcmp(name, "Primary:GUI_actual_scaling_factor") ||
            !std::strcmp(name, "GUI_actual_scaling_factor")) {
            s.actualScaleKnown = true;
            s.native->actualScale = val;
            dpi.actualScaleFactor = fval;
            dpi.recordDpiChange(fval, dpi.retinaScaleFactor);
        } else if (!std::strcmp(name, "Primary:GUI_scaling_factor") ||
                   !std::strcmp(name, "GUI_scaling_factor")) {
            s.primaryScale = val;
            dpi.guiScaleFactor = fval;
        } else if (!std::strcmp(name, "GUI_application_scaling_factor")) {
            s.applicationScale = val;
            dpi.recordDpiChange(fval, dpi.retinaScaleFactor);
        } else {
            return SFWP_UNSUPPORTED;
        }
        s.native->invalidateViews();
        return SF_OK;
    });
}
"""


class UiHiDpiTests(unittest.TestCase):
    def _build_and_run(self, custom_view: bool) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            gen_dir = folder / "gen"
            custom_dir = folder / "custom"
            gen_dir.mkdir()
            custom_dir.mkdir()

            block = ROOT / "tests/ref_plugins/ref_block"
            model = parse_plugin_project(block)
            profile, desc, _, _ = _emit_profile_and_desc(model)
            for name, content in (("profile", profile), ("plugin_desc", desc), ("registry", model["registry_inc"])):
                (gen_dir / f"{name}.inc").write_text(content, encoding="ascii")
            (folder / "size_probe.cpp").write_text(SIZE_PROBE_TU, encoding="ascii")
            (folder / "lab_bridge.cpp").write_text(LAB_BRIDGE_TU, encoding="ascii")

            if custom_view:
                (custom_dir / "project_view.hpp").write_text(CUSTOM_PROJECT_VIEW, encoding="ascii")
                (custom_dir / "project_panel.hpp").write_text(CUSTOM_PROJECT_PANEL, encoding="ascii")

            mock_win = ROOT / "tests/linux_rt/control"
            ctrl_dir = ROOT / "runtime/control"
            base_flags = [
                "g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                "-ffunction-sections", "-fdata-sections",
                "-DSFWP_BLOCK_EFFECT", "-DSFWP_PROXY", f"-DSFWP_VIEW_CAPACITY={model['visible_capacity']}",
                "-I", str(gen_dir), "-I", str(mock_win),
                "-I", str(ROOT / "include"), "-I", str(ctrl_dir),
            ]

            # Compile standalone control/UI TUs WITHOUT -Icustom_dir to enforce zero cross-TU ODR drift!
            standalone_tus = [
                ctrl_dir / "control_entry.cpp",
                ctrl_dir / "proxy_dpi.cpp",
                ctrl_dir / "proxy_registry.cpp",
                ctrl_dir / "proxy_transaction.cpp",
                ctrl_dir / "proxy_telemetry.cpp",
                ctrl_dir / "proxy_commands.cpp",
                ctrl_dir / "proxy_ui.cpp",
                ctrl_dir / "proxy_input.cpp",
                folder / "size_probe.cpp",
            ]
            objs = []
            for idx, src in enumerate(standalone_tus):
                obj = folder / f"tu_{idx}.o"
                subprocess.run([*base_flags, "-c", str(src), "-o", str(obj)], check=True)
                objs.append(str(obj))

            # Compile lab_bridge.cpp (proxy_ui.inc) and test_ui_hidpi.cpp WITH -Icustom_dir when custom_view is enabled.
            lab_flags = [*base_flags, *(["-I", str(custom_dir)] if custom_view else [])]
            lab_obj = folder / "lab_bridge.o"
            subprocess.run([*lab_flags, "-c", str(folder / "lab_bridge.cpp"), "-o", str(lab_obj)], check=True)
            objs.append(str(lab_obj))

            main_flags = [*lab_flags, "-Wl,--gc-sections", *(["-DTEST_CUSTOM_VIEW_MODE=1"] if custom_view else [])]
            exe = folder / "test_ui_hidpi"
            subprocess.run(
                [*main_flags, str(ROOT / "tests/linux_rt/test_ui_hidpi.cpp"), *objs, "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True, timeout=15)

    def test_default_panel_lru_and_key_passthrough(self):
        self._build_and_run(custom_view=False)

    def test_custom_view_odr_fallback_dpi_and_leave_release(self):
        self._build_and_run(custom_view=True)


if __name__ == "__main__":
    unittest.main()
