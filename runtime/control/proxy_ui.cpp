// 4-Layer HiDPI Vector Control Panel rendering, frame cache, redraw diffing,
// GraphicStream emission/validation, and window lifecycle exports.
#ifdef SFWP_PROXY
#include "proxy_view_state.hpp"
#include "sfwp/graphic_stream.hpp"
#include "gui/viewport_transform.hpp"
#include "gui/control_renderer.hpp"
#include "proxy_canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#if __has_include("sfwp_tier2_assets.inc")
#define SFWP_HAS_TIER2_ASSETS 1
namespace sfwp_tier2 {
#include "sfwp_tier2_assets.inc"
inline bool allowAsset(const char *name, std::size_t len, void *) noexcept {
    if (!name || !len) return false;
    for (const char *allowed : kAllowedNamedAssets) {
        if (!allowed) continue;
        if (std::strlen(allowed) == len && std::memcmp(allowed, name, len) == 0) return true;
    }
    return false;
}
} // namespace sfwp_tier2
#endif

#ifdef SFWP_VIEW_CAPACITY
extern "C" int sfwpPanelPage(void *, int);
#endif

namespace sfview {

sfwp::gui::ViewportTransform makeViewport(const sfbridge::Native &n, float logicalW, float logicalH,
                                          float eventScaleFactor, bool applyOrigin) noexcept {
    const float ox = applyOrigin ? static_cast<float>(n.originX) : 0.f;
    const float oy = applyOrigin ? static_cast<float>(n.originY) : 0.f;
    auto synced = n.dpiState;
    synced.actualScaleFactor = sfwp::gui::ViewportTransform::sanitizeScale(static_cast<float>(n.actualScale));
    return sfwp::gui::ViewportTransform::makeNegotiated(
        logicalW, logicalH, synced, ox, oy, synced.effectiveScalingMode(), eventScaleFactor);
}

void logicalViewSize(sfproxy::Slot &slot, const char *name, float &outW, float &outH) noexcept {
    auto &n = *slot.native;
    SfRect r{};
    const int rc = (name && *name)
        ? slot.api().WP_GetViewRectForGui(&slot.h, name, &r)
        : slot.api().WP_GetViewRect(&slot.h, &r);
    if (rc == SF_OK && r.right > r.left && r.bottom > r.top) {
        outW = float(r.right - r.left);
        outH = float(r.bottom - r.top);
        if (!name || !*name || !std::strcmp(name, "Primary")) {
            n.viewLogicalW = outW;
            n.viewLogicalH = outH;
        }
        return;
    }
    if (!name || !*name || !std::strcmp(name, "Primary")) {
        const auto &cached = n.panel.bounds;
        if (cached.right > cached.left && cached.bottom > cached.top) {
            outW = float(cached.right - cached.left);
            outH = float(cached.bottom - cached.top);
            return;
        }
    }
    outW = (std::isfinite(n.viewLogicalW) && n.viewLogicalW > 0.f) ? n.viewLogicalW : 480.f;
    outH = (std::isfinite(n.viewLogicalH) && n.viewLogicalH > 0.f) ? n.viewLogicalH : 320.f;
}

TelemetryRevision captureTelemetryRevision(const sfbridge::Native &n,
                                           const sfwp::gui::ViewportTransform &vp) noexcept {
    TelemetryRevision rev{};
    rev.telemSeq = n.remoteTelemetry.frame.seq;
    rev.telemAccepted = n.remoteTelemetry.acceptedFrames;
    rev.specSeq = n.spectrumHeader.seq;
    rev.specAccepted = n.spectrumAcceptedFrames;
    rev.rawUpdates = n.rawTelemetryUpdates;
    if (n.held) {
        std::uint64_t sig = 0xcbf29ce484222325ull;
        auto mix = [&](std::uint32_t v) noexcept {
            sig ^= static_cast<std::uint64_t>(v);
            sig *= 0x100000001b3ull;
        };
        const unsigned chCount = sfbridge::outputCapacity < 2u ? sfbridge::outputCapacity : 2u;
        for (unsigned c = 0; c < chCount; ++c) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &n.meters.peak[c], sizeof(bits));
            mix(bits);
            mix(n.meters.clip[c]);
        }
        rev.meterSignature = sig;
    }
    rev.surfaceW = vp.surfaceWidth();
    rev.surfaceH = vp.surfaceHeight();
    rev.scaleMode = static_cast<std::uint8_t>(vp.mode);
    return rev;
}

ViewSnapshot captureViewSnapshot(const sfproxy::Slot &slot,
                                 const sfwp::gui::ViewportTransform &vp) noexcept {
    ViewSnapshot snap{};
    snap.recallEpoch = slot.recallEpoch;
    snap.parameterCount = slot.api().descriptor ? slot.api().descriptor->count : 0u;
    snap.reportedDelay = slot.reportedDelay();
    if (!slot.native) return snap;
    const auto &n = *slot.native;
    snap.bindingGeneration = n.bindingGeneration;
    snap.drag = n.drag;
    snap.secondDrag = n.secondDrag;
    snap.dropSource = n.dropSource;
    snap.dropTarget = n.dropTarget;
    snap.selected = n.selected;
    snap.focus = n.focus;
    snap.originX = n.originX;
    snap.originY = n.originY;
    snap.actualScale = n.actualScale;
    snap.primaryActive = (n.primaryView != nullptr);
    snap.remoteMeters = n.remoteMetersActive();
    for (unsigned i = 0; i < SFWP_PARAMS; ++i) {
        snap.activeFingerPrimary[i] = n.fingers[0][i].active;
    }
    snap.dpi = n.dpiState;
    snap.telemetry = captureTelemetryRevision(n, vp);
    return snap;
}

} // namespace sfview

namespace sfpanel {

namespace {

struct Header {
    uint32_t type = 0x4d545342, size = 112, reserved[4]{}, width = 0, height = 0, format[4]{1, 0, 0, 0};
    char name[64] = "Primary";
};
static_assert(sizeof(Header) == 112);

bool sameRect(const SfRect &a, const SfRect &b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool samePanel(const sfbridge::Native::PanelCache &cache, const SfRect &r, const SfDrawList &list) noexcept {
    if (cache.bytes.empty() || !sameRect(cache.bounds, r) || cache.content.count != list.count) return false;
    // Compare the visible state, not struct padding or addresses. This also
    // catches changes from automation, A/B, MIDI and scene recall.
    for (unsigned j = 0; j < list.count; j++) {
        const auto &a = cache.content.items[j], &b = list.items[j];
#ifdef SFWP_VIEW_CAPACITY
        if (a.vertical != b.vertical || a.verticalPosition != b.verticalPosition ||
            std::strcmp(a.verticalLabel, b.verticalLabel) || std::strcmp(a.verticalDisplay, b.verticalDisplay))
            return false;
#endif
        if (a.control != b.control || sfwp::controls::action(a) != sfwp::controls::action(b) ||
            sfwp::controls::readOnly(a) != sfwp::controls::readOnly(b) ||
            !sameRect(a.rect, b.rect) || a.normalized != b.normalized ||
            a.highlighted != b.highlighted || std::strcmp(a.label, b.label) ||
            std::strcmp(a.display, b.display))
            return false;
    }
    return true;
}

bool sameParams(const SfParams &a, const SfParams &b) noexcept {
    return a.count == b.count && a.rate == b.rate && a.muted == b.muted && a.bypassed == b.bypassed &&
           std::equal(a.values, a.values + a.count, b.values);
}

void drawDefaultPanel(VectorCanvas &canvas, sfproxy::Slot &slot, const SfRect &r,
                      const SfDrawList &list, const float (&curve)[256], int only, bool graph) {
    sfwp::gui::ControlRenderer<VectorCanvas> renderer;
    // A partial stream clears only its own rows, including old
    // handles. Painting the entire background would erase siblings.
#ifdef SFWP_VIEW_CAPACITY
    if (graph || only < 0)
#endif
    {
#ifdef SFWP_VIEW_CAPACITY
        const int pageNum = (!graph && sfwp::controls::pages > 1) ? (sfwpPanelPage(&slot.h, -1) + 1) : 1;
        const int pageCount = (!graph && sfwp::controls::pages > 1) ? sfwp::controls::pages : 1;
#else
        const int pageNum = 1;
        const int pageCount = 1;
#endif
        renderer.drawPanelBackdrop(canvas, r.right, r.bottom, slot.api().descriptor->name,
                                   pageNum, pageCount, slot.api().descriptor->vendor);
    }
    if (graph) {
        float dbValues[128]{};
        for (int i = 0; i < 128; ++i) dbValues[i] = curve[2 * i + 1];
        renderer.drawResponseCurve(canvas, 20.f, 44.f, 440.f, 104.f, dbValues, 128u);
    }
    for (unsigned i = 0; i < list.count; i++) {
        const SfDraw &d = list.items[i];
        const int y = d.rect.top;
        const int x = d.rect.left;
        const int width = d.rect.right - d.rect.left;
        const int height = d.rect.bottom - y;
#ifdef SFWP_VIEW_CAPACITY
        if (only >= 0) canvas.box(x - 4, y, width + 8, height, renderer.theme.bgPanel >> 8);
        const unsigned activeComp = (slot.b.symbol && std::strlen(slot.b.symbol) == 4)
                                        ? sfbridge::code(slot.b.symbol) : 0u;
        const auto style = sfwp::controls::viewStyleFor(d.control, d.vertical, d.rect, activeComp);
        using Style = sfwp::controls::ControlStyle;
        if (style == Style::knob) {
            renderer.drawKnob(canvas, float(x), float(y), float(width), float(height),
                              float(d.normalized), d.highlighted, d.label, d.display);
            continue;
        }
        if (style == Style::toggle) {
            renderer.drawToggle(canvas, float(x), float(y), float(width), float(height),
                                float(d.normalized), d.highlighted, d.label, d.display);
            continue;
        }
        if (style == Style::marker || d.vertical >= 0) {
            renderer.drawXYMarker(canvas, float(x), float(y), float(width), float(height),
                                  float(d.normalized), float(d.verticalPosition), d.highlighted,
                                  d.label, d.display, d.verticalLabel, d.verticalDisplay);
            continue;
        }
        if (style == Style::button || style == Style::radioButton) {
            renderer.drawButton(canvas, float(x), float(y), float(width), float(height),
                                float(d.normalized), d.highlighted, style == Style::radioButton,
                                d.label, d.display);
            continue;
        }
        if (style == Style::popup || style == Style::textEntry || style == Style::digitDisplay ||
            style == Style::incDec || style == Style::textKnob || style == Style::pluginSpecific) {
            const int variant = (style == Style::popup) ? 0
                : (style == Style::textEntry) ? 1
                : (style == Style::digitDisplay) ? 2
                : (style == Style::incDec) ? 3 : 4;
            renderer.drawField(canvas, float(x), float(y), float(width), float(height),
                               d.highlighted, variant, d.label, d.display);
            continue;
        }
        if (style == Style::vuMeter || style == Style::multipartVuMeter) {
            renderer.drawVuMeter(canvas, float(x), float(y), float(width), float(height),
                                 float(d.normalized), d.highlighted, style == Style::multipartVuMeter,
                                 d.label, d.display);
            continue;
        }
        if (style == Style::arc || style == Style::rotationKnobMeter) {
            renderer.drawArcControl(canvas, float(x), float(y), float(width), float(height),
                                    float(d.normalized), d.highlighted, style == Style::rotationKnobMeter,
                                    d.label, d.display);
            continue;
        }
        if (style == Style::scroller) {
            renderer.drawScroller(canvas, float(x), float(y), float(width), float(height),
                                  float(d.normalized), d.highlighted, d.label, d.display);
            continue;
        }
        if (style == Style::graph) {
            float miniCurve[16]{};
            for (int k = 0; k < 16; ++k) {
                miniCurve[k] = -24.f + 30.f * float(d.normalized);
            }
            canvas.fillRoundedRect(float(x), float(y), float(width), float(height), 4.f,
                                   renderer.theme.bgControl);
            renderer.drawResponseCurve(canvas, float(x) + 4.f, float(y) + 4.f,
                                       std::max(4.f, float(width) - 8.f),
                                       std::max(4.f, float(height) - 8.f), miniCurve, 16u);
            continue;
        }
#endif
        renderer.drawSlider(canvas, float(x), float(y), float(width), float(height),
                            float(d.normalized), d.highlighted, sfwp::controls::readOnly(d),
                            d.label, d.display);
    }
}

} // namespace

int clearOutput(sfproxy::Slot &slot, void *out, int rc) {
    try { if (out && slot.b.assignBytes) slot.b.assignBytes(out, "", 0); }
    catch (...) { return SF_INTERNAL; }
    return rc;
}

int render(sfproxy::Control &guard, sfproxy::Slot &slot, void *out, const char *name, int only, bool graph) {
    if (!out || (name && *name && std::strcmp(name, "Primary"))) return clearOutput(slot, out, SF_INVALID);
    if (!slot.b.assignBytes || !slot.b.getBytes || !slot.b.getLength) return SF_STATE;
    sfproxy::flushDirtyCoefs(guard);
    const auto &hooks = customHooks();
    auto &native = *slot.native;
    if (hooks.isCustomView && !graph) {
        // The per-control and main panel requests describe the same complete
        // response. A second request in one host tick can reuse the first.
        only = -1;
    }
    auto &cache = only < 0 ? native.panel : native.control;
    auto &bytes = graph ? native.graph.bytes : cache.bytes;
    auto present = [&]() {
        int rc;
        try { rc = slot.b.assignBytes(out, bytes.data(), bytes.size()); }
        catch (...) { return int(SF_INTERNAL); }
        return rc ? clearOutput(slot, out, rc) : int(SF_OK);
    };
    SfDrawList list{};
    SfRect r{};
    SfParams params{};
    float curve[256]{};
    sfwp::gui::ViewportTransform viewport{};
    sfview::TelemetryRevision currentTelem{};
    if (graph) {
        // The local response is a pure function of SfParams (plus telemetry state).
        // Avoid recomputing all 128 frequency bins on every unchanged graph poll.
        int rc = slot.api().WP_UpdateAlgBuf(&slot.h, &params);
        if (rc || params.count > SFWP_PARAMS) return clearOutput(slot, out, rc ? rc : SF_FORMAT);
        r = {0, 0, 160, 480};
        viewport = sfview::makeViewport(native, float(r.right), float(r.bottom), 1.f);
        const auto snap = sfview::captureViewSnapshot(slot, viewport);
        currentTelem = snap.telemetry;
        if (!bytes.empty() && native.graph.control == only &&
            sameParams(params, native.graph.params) &&
            native.graph.telemetry == currentTelem)
            return present();
        SfBytes target{curve, sizeof(curve), 0};
        rc = only < 0 ? slot.api().WP_GetGraphDataAsGraphicStream(&slot.h, &target)
                      : slot.api().WP_GetGraphDataAsGraphicStreamForControl(&slot.h, only, &target);
        if (rc || target.length != sizeof(curve)) return clearOutput(slot, out, rc ? rc : SF_SIZE);
        for (float value : curve)
            if (!std::isfinite(value)) return clearOutput(slot, out, SF_FORMAT);
    } else {
        int rc = slot.api().WP_GetViewRect(&slot.h, &r);
        if (rc) return clearOutput(slot, out, rc);
#if __has_include("project_panel.hpp")
#ifdef SFWP_VIEW_CAPACITY
        if (native.page < 0 || sfwpPanelPage(&slot.h, native.page) != native.page)
            return clearOutput(slot, out, SF_INVALID);
#endif
        rc = slot.api().WP_UpdateAlgBuf(&slot.h, &params);
        if (rc || params.count != slot.api().descriptor->count) return clearOutput(slot, out, rc ? rc : SF_FORMAT);
        rc = slot.api().WP_GetDrawInstructions(&slot.h, &list);
#else
        rc = only < 0 ? slot.api().WP_GetDrawInstructions(&slot.h, &list)
                      : slot.api().WP_GetDrawInstructionsForControl(&slot.h, only, &list, name);
#endif
        if (rc) return clearOutput(slot, out, rc);
        if (only >= 0 && !list.count) return clearOutput(slot, out, SF_OK);
        if (!list.count || list.count > SFWP_VIEWS || r.left || r.top ||
            r.right < 160 || r.bottom < 64 || r.right > 16384 || r.bottom > 16384)
            return clearOutput(slot, out, SF_FORMAT);
        viewport = sfview::makeViewport(native, float(r.right), float(r.bottom), 1.f);
        const auto snap = sfview::captureViewSnapshot(slot, viewport);
        currentTelem = snap.telemetry;
        for (unsigned i = 0; i < list.count; i++) {
            auto &d = list.items[i];
            const int index = d.control;
            if (!slot.valid(index) || !std::isfinite(d.normalized) ||
                !std::memchr(d.label, 0, sizeof d.label) || !std::memchr(d.display, 0, sizeof d.display) ||
                d.rect.left < 4 || d.rect.right > r.right - 4 || d.rect.left >= d.rect.right ||
                d.rect.top < 0 || d.rect.top + 38 > r.bottom)
                return clearOutput(slot, out, SF_FORMAT);
            d.normalized = std::clamp(d.normalized, 0., 1.);
            d.highlighted = d.highlighted || snap.drag == index || snap.secondDrag == index ||
                            snap.activeFingerPrimary[index] || snap.dropTarget == index;
#ifdef SFWP_VIEW_CAPACITY
            if (d.vertical >= 0) {
                const int j = d.vertical;
                if (j == index || !slot.valid(j) || !std::isfinite(d.verticalPosition) ||
                    !std::memchr(d.verticalLabel, 0, sizeof d.verticalLabel) ||
                    !std::memchr(d.verticalDisplay, 0, sizeof d.verticalDisplay) ||
                    d.rect.bottom > r.bottom || d.rect.bottom - d.rect.top < 64 ||
                    d.rect.right - d.rect.left < 96)
                    return clearOutput(slot, out, SF_FORMAT);
                d.verticalPosition = std::clamp(d.verticalPosition, 0., 1.);
                d.highlighted = d.highlighted || snap.secondDrag == j || snap.drag == j ||
                                snap.activeFingerPrimary[j] || snap.dropTarget == j;
            }
#endif
        }
        const bool telemUnchanged = cache.telemetry == currentTelem;
#if __has_include("project_panel.hpp")
#ifdef SFWP_CUSTOM_VIEW
        if (hooks.refresh) {
            try {
                hooks.refresh(slot, params);
                if (native.coefsDirty) {
                    sfproxy::flushDirtyCoefs(guard);
                    (void)slot.api().WP_UpdateAlgBuf(&slot.h, &params);
                }
            } catch (...) {
                bytes.clear();
                return clearOutput(slot, out, SF_INTERNAL);
            }
        }
        if (!sameParams(cache.frame, params) || !telemUnchanged) cache.bytes.clear();
#endif
        if (telemUnchanged &&
            (only < 0 ? native.panelPage : native.controlPage) == native.page &&
            (only < 0 ? native.panelRate : native.controlRate) == params.rate &&
            samePanel(cache, r, list))
            return present();
#else
        if (telemUnchanged && samePanel(cache, r, list)) return present();
#endif
    }
    try {
        HMODULE lib = slot.native->lib;
        sfbridge::Object mem;
        mem.make(lib, "??0WCStMemObj@Utils@" SF_TAG "@@QEAA@XZ", "??1WCStMemObj@Utils@" SF_TAG "@@QEAA@XZ");
        Header header;
        header.width = viewport.surfaceWidth();
        header.height = viewport.surfaceHeight();
        {
            sfbridge::Object writer, stream;
            writer.make(lib,
                        "??0WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAA@AEAVWCStMemObj@Utils@" SF_TAG "@@_K@Z",
                        "??1WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAA@XZ", mem.data, uint64_t(1024));
            stream.make(lib,
                        "??0WCStGSStreamStructWriter@" SF_GS_TAG
                        "@@QEAA@AEAVWCGraphicStreamBinaryWriter@1@AEBUSGSStream@@@Z",
                        "??1WCStGSStreamStructWriter@" SF_GS_TAG "@@UEAA@XZ", writer.data, &header);
            VectorCanvas canvas(writer.data, lib, viewport);
            if (!graph && hooks.isCustomView && hooks.paintCustom) {
                hooks.paintCustom(canvas, params, slot);
            } else if (!graph && hooks.hasProjectPanel && hooks.paintPanel) {
#if __has_include("project_panel.hpp")
                hooks.paintPanel(canvas, params, list, native.page);
#else
                hooks.paintPanel(canvas, params, list, 0);
#endif
            } else {
                drawDefaultPanel(canvas, slot, r, list, curve, only, graph);
            }
        }
        const auto size = slot.b.getLength(mem.data);
        auto ptr = sfwp::graphics::validStreamSize(size) ? static_cast<const char *>(slot.b.getBytes(mem.data)) : nullptr;
        if (!sfwp::host::validBytes(ptr, size)) {
            bytes.clear();
            return clearOutput(slot, out, SF_FORMAT);
        }
        // Atomic validation into a candidate buffer before publishing to cache or host.
        std::vector<char> candidate(ptr, ptr + size);
        sfwp::graphics::ValidationPolicy policy{};
#ifdef SFWP_HAS_TIER2_ASSETS
        if constexpr (std::size(sfwp_tier2::kAllowedNamedAssets) > 0) {
            policy.maxTier = sfwp::graphics::Tier::Tier2_NamedAssets;
            policy.allowNamedAsset = &sfwp_tier2::allowAsset;
        }
#endif
        const sfwp::graphics::GraphicStreamValidator validator{policy};
        const int validation = validator.validate(candidate.data(), size, &header, sizeof(header), candidate.data());
        if (validation != SF_OK) {
            bytes.clear();
            return clearOutput(slot, out, validation);
        }
        bytes.swap(candidate);
        // Publish only completed streams. Failure must never associate new
        // content with the previous stream or leave stale pixels in the host.
        if (graph) {
            native.graph.params = params;
            native.graph.control = only;
            native.graph.telemetry = currentTelem;
        } else {
            cache.bounds = r;
            cache.content = list;
#ifdef SFWP_CUSTOM_VIEW
            cache.frame = params;
#endif
#if __has_include("project_panel.hpp")
            (only < 0 ? native.panelPage : native.controlPage) = native.page;
            (only < 0 ? native.panelRate : native.controlRate) = params.rate;
#endif
            cache.telemetry = currentTelem;
        }
        return present();
    } catch (...) {
        bytes.clear();
        return clearOutput(slot, out, SF_INTERNAL);
    }
}

void releaseCaches(sfbridge::Native &n) noexcept {
    // Free even large retained capacities on close, including dispose without deactivate.
    std::vector<char>().swap(n.panel.bytes);
    std::vector<char>().swap(n.control.bytes);
    std::vector<char>().swap(n.graph.bytes);
}

void activate(sfproxy::Control &access, void *target, int x, int y) {
    auto &n = *access.slot->native;
    if (n.primaryView == target && n.originX == x && n.originY == y) return;
    sfproxy::endGestures(access);
    n.resetPrimaryInput();
    releaseCaches(n);
    n.primaryView = target;
    n.originX = x;
    n.originY = y;
}

} // namespace sfpanel

API WP_GetDrawInstructions(void *key, void *out) {
    return sfproxy::withControl(key, [&](sfproxy::Control &g, sfproxy::Slot &s) -> int {
        return sfpanel::render(g, s, out, nullptr, -1);
    });
}

API WP_GetDrawInstructionsForGui(void *key, const char *name, void *out) {
    return sfproxy::withControl(key, [&](sfproxy::Control &g, sfproxy::Slot &s) -> int {
        return sfpanel::render(g, s, out, name, -1);
    });
}

API WP_GetDrawInstructionsForControl(void *key, uint64_t id, void *out) {
    return sfproxy::withControl(key, [&](sfproxy::Control &g, sfproxy::Slot &s) -> int {
        return id < s.api().descriptor->count ? sfpanel::render(g, s, out, nullptr, int(id))
                                              : sfpanel::clearOutput(s, out, SF_INVALID);
    });
}

API WP_GetGraphDataAsGraphicStream(void *key, void *out) {
    return sfproxy::withControl(key, [&](sfproxy::Control &g, sfproxy::Slot &s) -> int {
        return sfpanel::render(g, s, out, nullptr, -1, true);
    });
}

API WP_GetGraphDataAsGraphicStreamForControl(void *key, uint64_t index, void *out) {
    return sfproxy::withControl(key, [&](sfproxy::Control &g, sfproxy::Slot &s) -> int {
        if (index >= s.api().descriptor->count) return sfpanel::clearOutput(s, out, SF_INVALID);
        return sfpanel::render(g, s, out, nullptr, int(index), true);
    });
}

API WP_GetViewRectForGui(void *key, const char *name, SfRect *r) {
    return sfproxy::withSlot(key, [&](sfproxy::Slot &s) -> int {
        if (!sfwp::host::valid(r)) return SF_INVALID;
        int rc = s.api().WP_GetViewRectForGui(&s.h, name, r);
        if (!rc && (!name || !*name || !std::strcmp(name, "Primary")) &&
            r->right > r->left && r->bottom > r->top) {
            s.native->viewLogicalW = float(r->right - r->left);
            s.native->viewLogicalH = float(r->bottom - r->top);
        }
        return rc;
    });
}

API WP_ActivateWindow(void *key, void *target, uint32_t offset) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        int rc = s.api().WP_ActivateWindow(&s.h, target, offset);
        if (!rc) sfpanel::activate(guard, target, int16_t(offset), int16_t(offset >> 16));
        return rc;
    });
}

API WP_ActivateWindowForGui(void *key, const char *name, void *target) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        int rc = s.api().WP_ActivateWindowForGui(&s.h, name, target);
        if (!rc && (!name || !*name || !std::strcmp(name, "Primary")))
            sfpanel::activate(guard, target, 0, 0);
        return rc;
    });
}

API WP_DeactivateWindow(void *key) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        int rc = s.api().WP_DeactivateWindow(&s.h);
        if (!rc) {
            sfproxy::endGestures(guard);
            s.native->resetPrimaryInput();
            sfpanel::releaseCaches(*s.native);
        }
        return rc;
    });
}

API WP_DeactivateWindowForGui(void *key, const char *name) {
    if (!name || !*name || !std::strcmp(name, "Primary")) return WP_DeactivateWindow(key);
    return sfproxy::withSlot(key, [&](sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        int rc = s.api().WP_DeactivateWindowForGui(&s.h, name);
        if (!rc && !std::strcmp(name, "Aux"))
            for (auto &contact : s.native->fingers[1]) contact = {};
        return rc;
    });
}

API WP_DisposeGUI(void *key) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        const int rc = s.api().WP_DisposeGUI(&s.h);
        if (rc) return rc;
        sfproxy::endGestures(guard);
        auto &n = *s.native;
        sfpanel::releaseCaches(n);
        n.resetPrimaryInput();
        for (auto &contact : n.fingers[1]) contact = {};
        return SF_OK;
    });
}

API WP_DisposeAdditionalGUIs(void *key) {
    return sfproxy::withSlot(key, [&](sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        int rc = s.api().WP_DisposeAdditionalGUIs(&s.h);
        if (!rc) for (auto &contact : s.native->fingers[1]) contact = {};
        return rc;
    });
}

#endif // SFWP_PROXY
