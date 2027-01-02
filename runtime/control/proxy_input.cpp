// Coordinate conversion, hit-testing, and mouse/wheel/touch/drag-drop/keyboard
// input adaptation. Every input coordinate space is transformed exactly once
// via sfwp::gui::ViewportTransform and edits flow through sfview::commit*.
#ifdef SFWP_PROXY
#include "proxy_view_state.hpp"
#include "sfwp/proxy_extensions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#ifdef SFWP_VIEW_CAPACITY
extern "C" int sfwpPanelPage(void *, int);
#endif

namespace sfview {

int commitParameterEdit(sfproxy::Control &access, int index, double value, bool continuous) {
    return sfproxy::userEdit(access, index, value, continuous);
}

int commitParameterEdits(sfproxy::Control &access, sfwp::controls::Change *changes,
                         unsigned count, bool continuous) {
    return sfproxy::userEdits(access, changes, count, continuous);
}

int commitBankSwitch(sfproxy::Control &access, uint32_t setupId) {
    return sfproxy::switchSetup(access, setupId);
}

int commitParameterReset(sfproxy::Control &access, int index) {
    auto &slot = *access.slot;
    if (!slot.valid(index)) return SF_INVALID;
    return commitParameterEdit(access, index,
                               sfwp::controls::reset(slot.api().descriptor->params[index], index),
                               false);
}

int commitParameterNudge(sfproxy::Control &access, int index, int delta) {
    auto &slot = *access.slot;
    if (!slot.valid(index)) return SF_INVALID;
    const auto &p = slot.api().descriptor->params[index];
    double x = 0.0;
    int rc = slot.api().WP_GetParamState(&slot.h, index, &x);
    if (rc) return rc;
    const double step = p.step > 0 ? p.step : (p.maximum - p.minimum) / 100.;
    return commitParameterEdit(access, index, std::clamp(x + step * delta, p.minimum, p.maximum), false);
}

} // namespace sfview

namespace sfinput {

using Action = sfwp::controls::Action;
using Anchor = sfbridge::Native::Anchor;

sfwp::gui::PointF hostPointToLogical(const sfbridge::Native &n,
                                     float viewW, float viewH,
                                     float rawX, float rawY,
                                     float eventScale) noexcept {
    const float scale = (std::isfinite(eventScale) && eventScale > 0.f) ? eventScale : 1.f;
    const auto viewport = sfview::makeViewport(n, viewW, viewH, scale, false);
    return viewport.toLogical(rawX, rawY);
}

int hitDrawListRow(const SfDrawList &draw, float logicalX, float logicalY, bool allowVertical) noexcept {
    if (draw.count > SFWP_VIEWS) return -1;
    for (unsigned j = 0; j < draw.count; ++j) {
        const auto &d = draw.items[j];
        if (sfwp::controls::readOnly(d) || (!allowVertical && sfwp::controls::vertical(d) >= 0)) continue;
        const auto &r = d.rect;
        if (sfwp::gui::ViewportTransform::containsLogical(
                logicalX, logicalY,
                float(r.left), float(r.top),
                float(r.right - r.left), float(r.bottom - r.top),
                5.f, 0.f)) {
            return int(j);
        }
    }
    return -1;
}

int hitDrawList(const SfDrawList &draw, float logicalX, float logicalY,
                unsigned paramCount, bool allowVertical, HitResult &out) noexcept {
    out = {};
    if (draw.count > SFWP_VIEWS) return SF_FORMAT;
    const int row = hitDrawListRow(draw, logicalX, logicalY, allowVertical);
    if (row < 0) return SF_OK;
    const auto &d = draw.items[row];
    const int vertical = sfwp::controls::vertical(d);
    const auto valid = [paramCount](int i) { return i >= 0 && unsigned(i) < paramCount && i < SFWP_PARAMS; };
    if (d.rect.left >= d.rect.right || !valid(d.control) ||
        (vertical >= 0 && (!valid(vertical) || vertical == d.control))) return SF_FORMAT;
    out.index = d.control;
    out.vertical = vertical;
    out.row = row;
    out.bounds = d.rect;
    out.anchor = {sfwp::controls::action(d), d.normalized, logicalX, logicalY};
    return SF_OK;
}

bool isControlBusy(const sfbridge::Native &n, int index) noexcept {
    if (index < 0 || index >= SFWP_PARAMS) return false;
    if (n.drag == index || n.secondDrag == index) return true;
    if (!n.gui) return false;
    for (const auto &viewContacts : n.gui->contacts) {
        for (const auto &c : viewContacts) {
            if (c.active && (c.owner == index || c.vertical == index)) return true;
        }
    }
    return false;
}

int readPointerEvent(sfproxy::Slot &slot, const void *event,
                     float (&pt)[2], sfbridge::EventDetails *outDetails) {
    if (!event) return SF_INVALID;
    sfview::syncDpiStateFromSlot(slot);
    const auto &probes = slot.native->probes;
    if (!probes.getMouseLocation || probes.getMouseLocation(event, pt) != pt) return SF_FORMAT;
    if (!std::isfinite(pt[0]) || !std::isfinite(pt[1])) return SF_INVALID;
    auto details = sfwpDpi::readEventDetails(probes, event);
    const float evScale = (std::isfinite(details.eventScale) && details.eventScale > 0.f)
                              ? sfwp::gui::ViewportTransform::sanitizeScale(details.eventScale)
                              : 1.f;
    details.eventScale = evScale;
    slot.native->dpiState.eventScaleFactor = evScale;
    if (outDetails) *outDetails = details;
    return SF_OK;
}

// Cancel exactly the captured control (both axes for a shared gesture).
// Contacts on unrelated parameters must survive a single re-registration.
void cancelBinding(sfproxy::Control &access, int index) {
    if (!access.slot->valid(index)) return;
    auto &n = *access.slot->native;
    int partner = -1;
    if (n.drag == index || n.secondDrag == index) {
        partner = n.drag == index ? n.secondDrag : n.drag;
        n.drag = n.secondDrag = -1;
        n.dragRect = {};
        n.dragOrigin = {};
        if (sfpanel::customHooks().hasProjectPanel && n.gui) {
            n.gui->contacts[0][0] = {};
        }
    }
    if (n.gui) {
        for (auto &view : n.gui->contacts) {
            for (auto &c : view) {
                if (!c.active) continue;
                if (c.owner == index || c.vertical == index) {
                    const int other = (c.owner == index) ? c.vertical : c.owner;
                    if (other >= 0) partner = other;
                    c = {};
                }
            }
        }
    }
    if (n.dropSource == index || n.dropTarget == index) n.dropSource = n.dropTarget = -1;
    if (n.selected == index || (partner >= 0 && n.selected == partner)) n.selected = -1;
    sfproxy::notify(access, index, sfproxy::Notice::end);
    if (partner >= 0) sfproxy::notify(access, partner, sfproxy::Notice::end);
}

namespace {

#ifdef SFWP_VIEW_CAPACITY
bool navigatePage(sfproxy::Control &access, float x, float y) {
    if constexpr (sfwp::controls::pages == 1) return false;
    auto &slot = *access.slot;
    if (y < 0 || y >= 35) return false;
    SfRect r{};
    if (slot.api().WP_GetViewRect(&slot.h, &r) || x < r.right - 168 || x >= r.right) return false;
    const int delta = x < r.right - 112 ? -1 : x >= r.right - 56 ? 1 : 0;
    const int page = sfwpPanelPage(&slot.h, -1);
    const int next = std::clamp(page + delta, 0, sfwp::controls::pages - 1);
    if (page == next) return true;
    auto &n = *slot.native;
    sfproxy::endGestures(access);
    n.releaseCapture();
    for (auto &contact : n.fingers[1]) contact = {};
    n.selected = n.focus = -1;
    sfwpPanelPage(&slot.h, next);
    n.invalidateViews();
    return true;
}
#endif

int applyPointerValues(sfproxy::Control &access, const SfRect &r, int i, int vertical,
                       float x, float y, bool primary, Anchor anchor, bool down, bool up) {
    auto &slot = *access.slot;
    if (!slot.valid(i) || r.right <= r.left || r.bottom <= r.top ||
        (vertical >= 0 && (!slot.valid(vertical) || i == vertical)))
        return SF_FORMAT;
    slot.native->focus = i;
    if (primary) slot.native->selected = i;
    const auto action = anchor.action;
    double position = std::clamp((double(x) - r.left) / (r.right - r.left), 0., 1.);
    if (action == Action::press || action == Action::release) {
        if (action == Action::press && !down) return SF_OK;
        if (action == Action::release && (!up || x < r.left - 5 || x > r.right + 5 || y < r.top || y >= r.bottom))
            return SF_OK;
        const unsigned n = sfwp::controls::choices(i);
        double current = 0;
        int rc = slot.api().WP_GetParamState(&slot.h, i, &current);
        if (rc) return rc;
        double next = current;
        if (n >= 2) {
            next = double((unsigned(current) + 1) % n);
        } else {
            const auto &p = slot.api().descriptor->params[i];
            const double step = p.step > 0 ? p.step : (p.maximum - p.minimum) / 20.;
            const double dir = (double(x) >= 0.5 * (double(r.left) + double(r.right))) ? 1. : -1.;
            next = std::clamp(current + dir * step, p.minimum, p.maximum);
        }
        if (primary) return sfview::commitParameterEdit(access, i, next, true);
        const sfwp::controls::Change edit{i, sfwp::controls::snap(slot.api().descriptor->params[i], i, next)};
        rc = sfwpCommitControls(&slot.h, &edit, 1);
        if (!rc) slot.controlsChanged();
        return rc;
    }
    if (action == Action::horizontal || action == Action::vertical) {
        if (down) return SF_OK;
        // Relative control: touching anywhere on the knob cannot snap its value.
        const double delta = action == Action::horizontal ? (x - anchor.x) : (anchor.y - y);
        position = std::clamp(anchor.position + delta / 200., 0., 1.);
    }
    sfwp::controls::Change values[2] = {{i, slot.physical(i, position * 1000.)}, {-1, 0}};
    unsigned count = 1;
    if (vertical >= 0) {
        const double upFrac = std::clamp((r.bottom - double(y)) / (r.bottom - r.top), 0., 1.);
        values[count++] = {vertical, slot.physical(vertical, upFrac * 1000.)};
    }
    if (primary) return sfview::commitParameterEdits(access, values, count, true);
    for (unsigned j = 0; j < count; j++) {
        auto &c = values[j];
        c.value = sfwp::controls::snap(slot.api().descriptor->params[c.index], c.index, c.value);
    }
    const int rc = sfwpCommitControls(&slot.h, values, count);
    if (!rc) slot.controlsChanged();
    return rc;
}

int handleMouse(sfproxy::Control &access, const void *event, int phase) {
    auto &slot = *access.slot;
    if (!access.isTopLevel()) return SF_STATE;
    auto &n = *slot.native;
    const auto &hooks = sfpanel::customHooks();
    // A new down or malformed release must not strand a gesture.
    auto release = [&](int rc) {
        const int prior = n.drag, other = n.secondDrag;
        n.drag = n.secondDrag = -1;
        if (prior >= 0) sfproxy::notify(access, prior, sfproxy::Notice::end);
        if (other >= 0) sfproxy::notify(access, other, sfproxy::Notice::end);
        return rc;
    };
    if (!phase) {
        release(SF_OK);
        n.selected = -1;
    }
    int i = n.drag;
    if (!event) return release(SF_INVALID);
    if (hooks.hasProjectPanel) {
        if (phase == kPhaseUp && i < 0 && !hooks.hasPointerEx) return SF_OK;
        if (phase == kPhaseMove && i < 0 && !hooks.wantsHover) return SF_OK;
    } else {
        if (phase && i < 0) return SF_OK;
    }
    try {
        alignas(8) float pt[2]{};
        sfbridge::EventDetails details{};
        int rc = readPointerEvent(slot, event, pt, &details);
        if (rc) return release(rc);
        // LV1 follows a drag sample with a synthetic origin move. Keep
        // capture; x=0 with a nonzero y remains a real leftmost position.
        if (phase == kPhaseMove && i >= 0 && pt[0] == 0.f && pt[1] == 0.f) return SF_OK;
        auto &gui = n.ensureGui();
        // WaveShell emits (-1,-1) when leaving a view. Release active custom-panel
        // gestures (momentary Solo/Audition) and clear hover/auto-grab state cleanly.
        if (pt[0] == -1.f && pt[1] == -1.f) {
            if (hooks.hasProjectPanel) {
                if (i >= 0 && hooks.pointer) {
                    const float endX = gui.hasLastMouse ? gui.lastMouseX : 0.f;
                    const float endY = gui.hasLastMouse ? gui.lastMouseY : 0.f;
                    (void)hooks.pointer(access, endX, endY, kPhaseUp, details);
                }
                release(SF_OK);
                gui.hasLastMouse = false;
                if (hooks.wantsHover && hooks.hover) {
                    (void)hooks.hover(access, -1.f, -1.f, details);
                }
                n.invalidateViews();
                return SF_OK;
            }
            gui.hasLastMouse = false;
            return release(SF_OK);
        }
        float viewW = 480.f, viewH = 320.f;
        sfview::logicalViewSize(slot, nullptr, viewW, viewH);
        const auto logical = hostPointToLogical(n, viewW, viewH, pt[0], pt[1], details.eventScale);
        gui.lastMouseX = logical.x;
        gui.lastMouseY = logical.y;
        gui.hasLastMouse = true;
        if (hooks.hasProjectPanel) {
            if (phase == kPhaseMove && i < 0) {
                return hooks.hover ? hooks.hover(access, logical.x, logical.y, details) : SF_OK;
            }
            rc = hooks.pointer ? hooks.pointer(access, logical.x, logical.y, phase, details) : SFWP_UNSUPPORTED;
        } else {
            if (!phase) {
#ifdef SFWP_VIEW_CAPACITY
                if (navigatePage(access, logical.x, logical.y)) return SF_OK;
#endif
                SfDrawList &list = gui.inputListScratch;
                list.count = 0;
                rc = slot.api().WP_GetDrawInstructions(&slot.h, &list);
                if (rc) return rc;
                HitResult hit{};
                rc = hitDrawList(list, logical.x, logical.y, slot.api().descriptor->count, true, hit);
                if (rc || hit.index < 0) return rc;
                if (isControlBusy(n, hit.index) || isControlBusy(n, hit.vertical)) return SF_OK;
                i = hit.index;
                n.drag = hit.index;
                n.secondDrag = hit.vertical;
                n.dragRect = hit.bounds;
                n.dragOrigin = hit.anchor;
            }
            rc = applyPointerValues(access, n.dragRect, i, n.secondDrag, logical.x, logical.y, true,
                                    n.dragOrigin, phase == kPhaseDown, phase == kPhaseUp);
        }
        return rc || phase == kPhaseUp ? release(rc) : rc;
    } catch (...) {
        return release(SF_INTERNAL);
    }
}

int handleTouch(sfproxy::Control &access, const char *name, const void *mem, bool *used) {
    auto &slot = *access.slot;
    if (!used) return SF_INVALID;
    *used = false;
    if (!access.isTopLevel()) return SF_STATE;
    const int view = (!name || !*name || !std::strcmp(name, "Primary")) ? 0
                   : !std::strcmp(name, "Aux") ? 1 : -1;
    if (view < 0) return SFWP_UNSUPPORTED;
    if (slot.api().descriptor->count > SFWP_PARAMS) return SF_FORMAT;
    auto &n = *slot.native;
    sfview::syncDpiStateFromSlot(slot);
    auto &gui = n.ensureGui();
    static_assert(sizeof(gui.touchPacketScratch) == sizeof(SfProxyTouch) * 128);
    const auto &hooks = sfpanel::customHooks();
    SfDrawList &draw = gui.inputListScratch;
    draw.count = 0;
    if (!hooks.hasProjectPanel) {
        int rc = slot.api().WP_GetDrawInstructionsForGui(&slot.h, name, &draw);
        if (rc) return rc;
        if (draw.count > SFWP_VIEWS) return SF_FORMAT;
    } else if (view != 0) {
        return SFWP_UNSUPPORTED;
    }
    // The host may reuse its memory object during a synchronous callback.
    unsigned char *data = gui.touchPacketScratch;
    SfBytes packet{};
    int rc = slot.borrowBytes(mem, packet, 0, sizeof(gui.touchPacketScratch), sizeof(SfProxyTouch));
    const auto bytes = packet.length;
    if (rc || !bytes) return rc;
    std::memcpy(data, packet.data, bytes);
    auto &contacts = gui.contacts[view];
    const auto epoch = slot.recallEpoch;
    auto releaseSlot = [&](int slotIdx) {
        if (slotIdx < 0 || unsigned(slotIdx) >= sfbridge::Native::GuiRuntimeState::kMaxTouchContacts) return;
        const int owner = contacts[slotIdx].owner;
        const int second = contacts[slotIdx].vertical;
        contacts[slotIdx] = {};
        if (!view) {
            if (owner >= 0) sfproxy::notify(access, owner, sfproxy::Notice::end);
            if (second >= 0) sfproxy::notify(access, second, sfproxy::Notice::end);
        }
    };
    // Validate the whole batch before changing any parameter or touch capture.
    for (size_t p = 0; p < bytes; p += sizeof(SfProxyTouch)) {
        SfProxyTouch t;
        std::memcpy(&t, data + p, sizeof(t));
        if (!std::isfinite(t.x) || !std::isfinite(t.y)) return SF_INVALID;
    }
    float viewW = 480.f, viewH = 320.f;
    sfview::logicalViewSize(slot, name, viewW, viewH);
    // Waves V17 delivers view-local coordinates for touch as well as mouse/wheel/drop.
    // ModeB_ScaledSurface divides by renderScale inside ViewportTransform::toLogical().
    constexpr float kTouchScale = 1.f;
    if (hooks.hasProjectPanel) {
        auto &finger = contacts[0];
        for (size_t pos = 0; pos < bytes; pos += sizeof(SfProxyTouch)) {
            if (slot.recallEpoch != epoch) break;
            SfProxyTouch t;
            std::memcpy(&t, data + pos, sizeof(t));
            if (t.ignored) continue;
            const bool down = (t.action & (2u | 32u)) != 0u;
            const bool cancel = (t.action & 0x80u) != 0u;
            const bool end = (t.action & 4u) != 0u;
            if (down && !cancel) {
                if (finger.active || n.drag >= 0) continue;
                finger = {t.contact, true};
            } else if (!finger.active || finger.id != t.contact) {
                continue;
            }
            const auto pt = hostPointToLogical(n, viewW, viewH, t.x, t.y, kTouchScale);
            sfbridge::EventDetails touchDetails{};
            touchDetails.eventScale = kTouchScale;
            touchDetails.button = 0;
            touchDetails.hasButton = !end && !cancel;
            touchDetails.hasClickCount = true;
            touchDetails.clickCount = 1;
            if (down && !cancel) {
                const auto ticks = std::chrono::steady_clock::now().time_since_epoch();
                const uint64_t rawMs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(ticks).count());
                const uint64_t nowMs = rawMs ? rawMs : 1ull;
                const bool dbl = (gui.lastTouchDownMs != 0 && nowMs >= gui.lastTouchDownMs &&
                                  (nowMs - gui.lastTouchDownMs) <= 380u &&
                                  std::hypot(pt.x - gui.lastTouchDownX, pt.y - gui.lastTouchDownY) <= 12.f);
                touchDetails.clickCount = dbl ? 2 : 1;
                gui.lastTouchDownMs = dbl ? 0u : nowMs;
                gui.lastTouchDownX = pt.x;
                gui.lastTouchDownY = pt.y;
            }
            gui.lastMouseX = pt.x;
            gui.lastMouseY = pt.y;
            gui.hasLastMouse = !end && !cancel;
            if (cancel && hooks.touchPointer) {
                (void)hooks.touchPointer(access, pt.x, pt.y, kPhaseUp, touchDetails);
            } else if (!cancel && hooks.touchPointer) {
                rc = hooks.touchPointer(access, pt.x, pt.y,
                                        down ? kPhaseDown : end ? kPhaseUp : kPhaseMove,
                                        touchDetails);
            }
            if (rc || cancel || end) {
                finger = {};
                if (n.drag >= 0) sfproxy::notify(access, n.drag, sfproxy::Notice::end);
                if (n.secondDrag >= 0) sfproxy::notify(access, n.secondDrag, sfproxy::Notice::end);
                n.drag = n.secondDrag = -1;
            }
            if (rc) return rc;
            *used = true;
        }
        return SF_OK;
    }
    for (size_t p = 0; p < bytes; p += sizeof(SfProxyTouch)) {
        if (slot.recallEpoch != epoch) break;
        SfProxyTouch t;
        std::memcpy(&t, data + p, sizeof(t));
        if (t.ignored) continue;
        const auto pt = hostPointToLogical(n, viewW, viewH, t.x, t.y, kTouchScale);
        const float x = pt.x, y = pt.y;
        int slotIdx = -1;
        for (unsigned sIdx = 0; sIdx < sfbridge::Native::GuiRuntimeState::kMaxTouchContacts; ++sIdx) {
            if (contacts[sIdx].active && contacts[sIdx].id == t.contact) {
                slotIdx = int(sIdx);
                break;
            }
        }
        if (t.action & 0x80u) {
            if (slotIdx >= 0) releaseSlot(slotIdx);
            continue;
        }
        if (t.action & (2u | 32u)) {
            if (slotIdx != -1) continue;
#ifdef SFWP_VIEW_CAPACITY
            if (!view && navigatePage(access, x, y)) {
                *used = true;
                break; // remaining records refer to the old page
            }
#endif
            const int row = hitDrawListRow(draw, x, y);
            if (row < 0) continue;
            const auto &binding = draw.items[row];
            const int i = binding.control;
            const int second = sfwp::controls::vertical(binding);
            if (!slot.valid(i) || (second >= 0 && (!slot.valid(second) || i == second))) return SF_FORMAT;
            if (isControlBusy(n, i) || isControlBusy(n, second)) continue;
            int freeSlot = -1;
            for (unsigned sIdx = 0; sIdx < sfbridge::Native::GuiRuntimeState::kMaxTouchContacts; ++sIdx) {
                if (!contacts[sIdx].active) {
                    freeSlot = int(sIdx);
                    break;
                }
            }
            if (freeSlot < 0) continue;
            contacts[freeSlot] = {t.contact, true, binding.rect, second, i,
                                  {sfwp::controls::action(binding), binding.normalized, x, y}};
            slotIdx = freeSlot;
        } else if (slotIdx < 0 || !(t.action & 5u)) {
            continue;
        }
        const auto captured = contacts[slotIdx];
        rc = applyPointerValues(access, captured.rect, captured.owner, captured.vertical, x, y, view == 0,
                                captured.origin, (t.action & (2u | 32u)) != 0u, (t.action & 4u) != 0u);
        if (slot.recallEpoch == epoch && (rc || (t.action & 4u))) releaseSlot(slotIdx);
        if (rc) return rc;
        *used = true;
    }
    return SF_OK;
}

int handleDrop(sfproxy::Control &access, const void *event, int phase) {
    auto &slot = *access.slot;
    if (!access.isTopLevel()) return SF_STATE;
    if (!event) return SF_INVALID;
    auto &n = *slot.native;
    auto &gui = n.ensureGui();
    SfDrawList &draw = gui.inputListScratch;
    draw.count = 0;
    int rc = slot.api().WP_GetDrawInstructions(&slot.h, &draw);
    if (rc) return rc;
    if (draw.count > SFWP_VIEWS) return SF_FORMAT;
    alignas(8) float pt[2]{};
    sfbridge::EventDetails evDetails{};
    try {
        int locRc = readPointerEvent(slot, event, pt, &evDetails);
        if (locRc) return locRc;
    } catch (...) {
        return SF_INTERNAL;
    }
    float viewW = 480.f, viewH = 320.f;
    sfview::logicalViewSize(slot, nullptr, viewW, viewH);
    const auto logical = hostPointToLogical(n, viewW, viewH, pt[0], pt[1], evDetails.eventScale);
    const int row = hitDrawListRow(draw, logical.x, logical.y);
    const int dest = (row < 0 || sfwp::controls::vertical(draw.items[row]) >= 0)
                         ? -1
                         : draw.items[row].control;
    if (dest >= 0 && !slot.valid(dest)) return SF_FORMAT;
    if (phase == 0) {
        if (n.dropSource != -1 || dest < 0) return SF_STATE;
        n.dropSource = n.dropTarget = dest;
        return SF_OK;
    }
    if (n.dropSource < 0) return SF_STATE;
    n.dropTarget = dest;
    if (phase == 1) return SF_OK;
    const int src = n.dropSource;
    n.dropSource = n.dropTarget = -1;
    if (dest < 0 || dest == src) return SF_OK;
    double value = 0;
    rc = slot.api().WP_GetParamState(&slot.h, src, &value);
    if (rc) return rc;
    const auto *params = slot.api().descriptor->params;
    const double normalized = sfwp::controls::fraction(params[src], src, value);
    return sfview::commitParameterEdit(access, dest,
                                       sfwp::controls::fromFraction(params[dest], dest, normalized),
                                       false);
}

int handleKey(void *key, const char *name, const void *event, bool *handled, bool press) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (!event || !handled || (name && *name && std::strcmp(name, "Primary"))) return SF_INVALID;
        *handled = false;
        try {
            const auto &probes = s.native->probes;
            if (!probes.getKeyChar && !probes.getKeyCode) return SF_FORMAT;
            const char c = probes.getKeyChar ? probes.getKeyChar(event) : '\0';
            const auto details = sfwpDpi::readEventDetails(probes, event);
            const auto &hooks = sfpanel::customHooks();
            if (hooks.hasProjectPanel && hooks.hasKeyEx && hooks.key) {
                if (!press) return SF_OK;
                const int rc = hooks.key(guard, details.keyCode, c, details.modifiers);
                if (rc != SFWP_UNSUPPORTED) {
                    *handled = true;
                    return rc;
                }
            }
            const bool isNudgeKey = (c == '+' || c == '=' || c == '-' || c == '0');
            if (!isNudgeKey) return SF_OK;
            const int index = s.native->focus;
            if (!s.valid(index)) return SF_OK;
            *handled = true;
            if (!press) return SF_OK;
            if (c == '0') return sfview::commitParameterReset(guard, index);
            return sfview::commitParameterNudge(guard, index, c == '-' ? -1 : 1);
        } catch (...) {
            return SF_INTERNAL;
        }
    });
}

} // namespace

} // namespace sfinput

API WP_DoMouseDown(void *key, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleMouse(guard, event, sfinput::kPhaseDown);
    });
}
API WP_DoMouseDownForGui(void *key, const char *name, const void *event) {
    if (name && *name && std::strcmp(name, "Primary")) return SFWP_UNSUPPORTED;
    return WP_DoMouseDown(key, event);
}
API WP_DoMouseMove(void *key, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleMouse(guard, event, sfinput::kPhaseMove);
    });
}
API WP_DoMouseMoveForGui(void *key, const char *name, const void *event) {
    if (name && *name && std::strcmp(name, "Primary")) return SFWP_UNSUPPORTED;
    return WP_DoMouseMove(key, event);
}
API WP_DoMouseUp(void *key, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleMouse(guard, event, sfinput::kPhaseUp);
    });
}
API WP_DoMouseUpForGui(void *key, const char *name, const void *event) {
    if (name && *name && std::strcmp(name, "Primary")) return SFWP_UNSUPPORTED;
    return WP_DoMouseUp(key, event);
}

API WP_DoMouseWheelForGui(void *key, const char *name, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (!event || (name && *name && std::strcmp(name, "Primary"))) return SF_INVALID;
        if (s.dispatching) return SF_STATE;
        try {
            const auto &probes = s.native->probes;
            if (!probes.getMouseWheelDelta) return SF_FORMAT;
            const int delta = probes.getMouseWheelDelta(event);
            if (!delta) return SF_OK;
            alignas(8) float pt[2]{};
            sfbridge::EventDetails details{};
            int rc = sfinput::readPointerEvent(s, event, pt, &details);
            if (rc) return rc;
            auto &n = *s.native;
            float viewW = 480.f, viewH = 320.f;
            sfview::logicalViewSize(s, nullptr, viewW, viewH);
            const auto logical = sfinput::hostPointToLogical(n, viewW, viewH, pt[0], pt[1], details.eventScale);
            const auto &hooks = sfpanel::customHooks();
            if (hooks.hasProjectPanel && hooks.wheel) {
                return hooks.wheel(guard, logical.x, logical.y, delta, details);
            }
            auto &gui = n.ensureGui();
            SfDrawList &list = gui.inputListScratch;
            list.count = 0;
            rc = s.api().WP_GetDrawInstructions(&s.h, &list);
            if (rc) return rc;
            sfinput::HitResult hit{};
            rc = sfinput::hitDrawList(list, logical.x, logical.y, s.api().descriptor->count, false, hit);
            if (rc || hit.index < 0) return rc;
            n.focus = n.selected = hit.index;
            return sfview::commitParameterNudge(guard, hit.index, (delta > 0) - (delta < 0));
        } catch (...) {
            return SF_INTERNAL;
        }
    });
}

API WP_DoMouseWheel(void *key, const void *event) {
    return WP_DoMouseWheelForGui(key, nullptr, event);
}

API WP_DoKeyDown(void *key, const void *event, bool *handled) {
    return sfinput::handleKey(key, nullptr, event, handled, true);
}
API WP_DoKeyUp(void *key, const void *event, bool *handled) {
    return sfinput::handleKey(key, nullptr, event, handled, false);
}
API WP_DoKeyDownForGui(void *key, const char *name, const void *event, bool *handled) {
    return sfinput::handleKey(key, name, event, handled, true);
}
API WP_DoKeyUpForGui(void *key, const char *name, const void *event, bool *handled) {
    return sfinput::handleKey(key, name, event, handled, false);
}

API WP_ClearTouchEventsMap(void *key) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        sfproxy::endGestures(guard);
        s.native->releaseCapture();
        return s.api().WP_ClearTouchEventsMap(&s.h);
    });
}

API WP_ClearTouchEventsMapForGui(void *key, const char *name) {
    if (!name || !*name || !std::strcmp(name, "Primary")) return WP_ClearTouchEventsMap(key);
    return sfproxy::withSlot(key, [&](sfproxy::Slot &s) -> int {
        if (s.dispatching) return SF_STATE;
        if (!std::strcmp(name, "Aux"))
            for (auto &contact : s.native->fingers[1]) contact = {};
        return s.api().WP_ClearTouchEventsMapForGui(&s.h, name);
    });
}

API WP_DoTouch(void *key, const void *mem, bool *used) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleTouch(guard, nullptr, mem, used);
    });
}

API WP_DoTouchForGui(void *key, const char *name, const void *mem, bool *used) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleTouch(guard, name, mem, used);
    });
}

API WP_DragDropStart(void *key, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleDrop(guard, event, 0);
    });
}

API WP_DragDropMove(void *key, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleDrop(guard, event, 1);
    });
}

API WP_DragDropStop(void *key, const void *event) {
    return sfproxy::withControl(key, [&](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfinput::handleDrop(guard, event, 2);
    });
}

#endif // SFWP_PROXY
