#ifndef OPENWSG_PROXY_VIEW_STATE_HPP
#define OPENWSG_PROXY_VIEW_STATE_HPP
// Narrow UI view-state snapshot and explicit edit-submission boundary.
// UI rendering (proxy_ui.cpp) and input/hit-testing (proxy_input.cpp) consume
// read-only snapshots of committed state + telemetry revision and submit edits
// strictly through sfview::commit* control transactions rather than mutating
// DSP binding epochs or raw Slot pool internals directly.
#ifdef SFWP_PROXY

#include "proxy_internal.hpp"
#include <cstdint>

namespace sfpanel {
struct VectorCanvas;
} // namespace sfpanel

namespace sfview {

// Narrow read-only view snapshot captured from committed Slot/Native state.
struct ViewSnapshot {
    uint64_t recallEpoch = 0;
    uint64_t bindingGeneration = 0;
    uint32_t parameterCount = 0;
    int32_t reportedDelay = 0;
    int drag = -1;
    int secondDrag = -1;
    int dropSource = -1;
    int dropTarget = -1;
    int selected = -1;
    int focus = 0;
    int originX = 0;
    int originY = 0;
    double actualScale = 1.0;
    bool primaryActive = false;
    bool remoteMeters = false;
    bool activeFingerPrimary[SFWP_PARAMS]{};
    sfwp::gui::DpiNegotiationState dpi{};
    TelemetryRevision telemetry{};
};

void syncDpiStateFromSlot(const sfproxy::Slot &slot) noexcept;
sfwp::gui::ViewportTransform makeViewport(const sfbridge::Native &n,
                                          float logicalW, float logicalH,
                                          float eventScaleFactor = 0.f,
                                          bool applyOrigin = true) noexcept;
void logicalViewSize(sfproxy::Slot &slot, const char *name,
                     float &outW, float &outH) noexcept;
TelemetryRevision captureTelemetryRevision(const sfbridge::Native &n,
                                           const sfwp::gui::ViewportTransform &vp) noexcept;
ViewSnapshot captureViewSnapshot(const sfproxy::Slot &slot,
                                 const sfwp::gui::ViewportTransform &vp) noexcept;

// Narrow explicit edit-submission interface (all edits flow through control transactions).
int commitParameterEdit(sfproxy::Control &access, int index, double value,
                        bool continuous = false);
int commitParameterEdits(sfproxy::Control &access, sfwp::controls::Change *changes,
                         unsigned count, bool continuous = false);
int commitBankSwitch(sfproxy::Control &access, uint32_t setupId);
int commitParameterReset(sfproxy::Control &access, int index);
int commitParameterNudge(sfproxy::Control &access, int index, int delta);

} // namespace sfview

namespace sfpanel {

// Compile-time author panel bridge populated once by proxy_ui.inc (inside lab.cpp)
// when project_panel.hpp / project_view.hpp exist, and default-disabled otherwise.
struct CustomPanelHooks {
    using CreateViewFn = void *(*)();
    using DestroyViewFn = void (*)(void *) noexcept;
    using DetachViewFn = void (*)(void *) noexcept;
    using RefreshFn = void (*)(sfproxy::Slot &, const SfParams &);
    using PaintCustomFn = void (*)(const VectorCanvas &, const SfParams &, sfproxy::Slot &);
    using PaintPanelFn = void (*)(const VectorCanvas &, const SfParams &, const SfDrawList &, int);
    using PointerFn = int (*)(sfproxy::Control &, float, float, int, const sfbridge::EventDetails &);
    using HoverFn = int (*)(sfproxy::Control &, float, float, const sfbridge::EventDetails &);
    using TouchPointerFn = int (*)(sfproxy::Control &, float, float, int, const sfbridge::EventDetails &);
    using WheelFn = int (*)(sfproxy::Control &, float, float, int, const sfbridge::EventDetails &);
    using KeyFn = int (*)(sfproxy::Control &, int, char, std::uint32_t);

    bool hasProjectPanel = false;
    bool isCustomView = false;
    bool hasPointerEx = false;
    bool wantsHover = false;
    bool hasKeyEx = false;
    uint32_t refreshHz = 30u;

    CreateViewFn createView = nullptr;
    DestroyViewFn destroyView = nullptr;
    DetachViewFn detachView = nullptr;
    RefreshFn refresh = nullptr;
    PaintCustomFn paintCustom = nullptr;
    PaintPanelFn paintPanel = nullptr;
    PointerFn pointer = nullptr;
    HoverFn hover = nullptr;
    TouchPointerFn touchPointer = nullptr;
    WheelFn wheel = nullptr;
    KeyFn key = nullptr;
};

const CustomPanelHooks &customHooks() noexcept;

int clearOutput(sfproxy::Slot &slot, void *out, int rc);
int render(sfproxy::Control &guard, sfproxy::Slot &slot, void *out, const char *name, int only, bool graph = false);
void releaseCaches(sfbridge::Native &n) noexcept;
void activate(sfproxy::Control &access, void *target, int x, int y);

} // namespace sfpanel

namespace sfinput {

inline constexpr int kPhaseDown = 0;
inline constexpr int kPhaseMove = 1;
inline constexpr int kPhaseUp = 2;
inline constexpr int kPhaseHover = 3;

struct HitResult {
    int index = -1;
    int vertical = -1;
    int row = -1;
    SfRect bounds{};
    sfbridge::Native::Anchor anchor{};
};

// Pure coordinate conversion and hit-testing helpers (single transform via ViewportTransform).
sfwp::gui::PointF hostPointToLogical(const sfbridge::Native &n,
                                     float viewW, float viewH,
                                     float rawX, float rawY,
                                     float eventScale) noexcept;
int hitDrawListRow(const SfDrawList &draw, float logicalX, float logicalY, bool allowVertical = true) noexcept;
int hitDrawList(const SfDrawList &draw, float logicalX, float logicalY,
                unsigned paramCount, bool allowVertical, HitResult &out) noexcept;
bool isControlBusy(const sfbridge::Native &n, int index) noexcept;
int readPointerEvent(sfproxy::Slot &slot, const void *event,
                     float (&pt)[2], sfbridge::EventDetails *outDetails = nullptr);
void cancelBinding(sfproxy::Control &access, int index);

} // namespace sfinput

#endif // SFWP_PROXY
#endif // OPENWSG_PROXY_VIEW_STATE_HPP
