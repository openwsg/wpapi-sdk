// Compile-time hook bridge for optional author project_panel.hpp / project_view.hpp.
// Default rendering, caching, redraw diffing, and input/hit-testing live in
// standalone translation units (proxy_ui.cpp and proxy_input.cpp).
#include "proxy_canvas.hpp"
#include "proxy_view_state.hpp"

namespace sfpanel {

#if __has_include("project_panel.hpp")
#define SFWP_PROJECT_PANEL
// Variadic forwarding fallbacks allow C++17/C++20 compile-time detection of
// optional extended input hooks (pointerEx, hover, wheelEx, keyEx) without
// copying non-copyable Control and with zero break for legacy project_panel.hpp.
namespace project {
struct HookFallback {};
template <typename... Args> inline HookFallback pointerEx(Args &&...) noexcept { return {}; }
template <typename... Args> inline HookFallback hover(Args &&...) noexcept { return {}; }
template <typename... Args> inline HookFallback wheelEx(Args &&...) noexcept { return {}; }
template <typename... Args> inline HookFallback keyEx(Args &&...) noexcept { return {}; }
} // namespace project
#include "project_panel.hpp"

namespace hooks {
inline constexpr bool hasPointerEx = !std::is_same_v<
    decltype(project::pointerEx(std::declval<Control &>(), 0.f, 0.f, 0,
                                std::declval<const sfbridge::EventDetails &>())),
    project::HookFallback>;
inline constexpr bool hasHoverEx = !std::is_same_v<
    decltype(project::hover(std::declval<Control &>(), 0.f, 0.f,
                            std::declval<const sfbridge::EventDetails &>())),
    project::HookFallback>;
inline constexpr bool hasHoverSimple = !std::is_same_v<
    decltype(project::hover(std::declval<Control &>(), 0.f, 0.f)),
    project::HookFallback>;
inline constexpr bool hasHover = hasHoverEx || hasHoverSimple;
inline constexpr bool hasWheelEx = !std::is_same_v<
    decltype(project::wheelEx(std::declval<Control &>(), 0.f, 0.f, 0.f,
                              std::declval<const sfbridge::EventDetails &>())),
    project::HookFallback>;
inline constexpr bool hasKeyEx = !std::is_same_v<
    decltype(project::keyEx(std::declval<Control &>(), 0, char(0), std::uint32_t(0))),
    project::HookFallback>;

template <typename R>
inline int unwrapResult(R r) noexcept {
    if constexpr (std::is_same_v<R, project::HookFallback>) {
        (void)r;
        return SFWP_UNSUPPORTED;
    } else {
        return static_cast<int>(r);
    }
}

#ifdef SFWP_CUSTOM_VIEW
void dispatchRefresh(sfproxy::Slot &s, const SfParams &p) {
    project::refresh(s, p);
}
void dispatchPaintCustom(const VectorCanvas &c, const SfParams &p, sfproxy::Slot &s) {
    project::paint(c, p, s);
}
#else
void dispatchPaintPanel(const VectorCanvas &c, const SfParams &p, const SfDrawList &l, int page) {
    project::paint(c, p, l, page);
}
#endif

int dispatchPointer(sfproxy::Control &c, float x, float y, int phase,
                    const sfbridge::EventDetails &d) {
    if constexpr (hasPointerEx) {
        return unwrapResult(project::pointerEx(c, x, y, phase, d));
    } else {
        return project::pointer(c, x, y, phase);
    }
}

int dispatchHover(sfproxy::Control &c, float x, float y, const sfbridge::EventDetails &d) {
    if constexpr (hasHoverEx) {
        return unwrapResult(project::hover(c, x, y, d));
    } else if constexpr (hasHoverSimple) {
        return unwrapResult(project::hover(c, x, y));
    } else if constexpr (hasPointerEx) {
        return unwrapResult(project::pointerEx(c, x, y, sfinput::kPhaseHover, d));
    } else {
        return project::pointer(c, x, y, sfinput::kPhaseMove);
    }
}

int dispatchTouchPointer(sfproxy::Control &c, float x, float y, int phase) {
    return project::pointer(c, x, y, phase);
}

int dispatchWheel(sfproxy::Control &c, float x, float y, int delta,
                  const sfbridge::EventDetails &d) {
    if constexpr (hasWheelEx) {
        return unwrapResult(project::wheelEx(c, x, y, float(delta), d));
    } else {
        return project::wheel(c, x, y, delta > 0 ? 1 : -1);
    }
}

int dispatchKey(sfproxy::Control &c, int keyCode, char ch, std::uint32_t mods) {
    return unwrapResult(project::keyEx(c, keyCode, ch, mods));
}
} // namespace hooks

const CustomPanelHooks &customHooks() noexcept {
    static const CustomPanelHooks kHooks = []() {
        CustomPanelHooks h{};
        h.hasProjectPanel = true;
#ifdef SFWP_CUSTOM_VIEW
        h.isCustomView = true;
        h.wantsHover = true;
        h.refreshHz = ProjectView::refreshHz;
        h.refresh = &hooks::dispatchRefresh;
        h.paintCustom = &hooks::dispatchPaintCustom;
#else
        h.isCustomView = false;
        h.wantsHover = (hooks::hasPointerEx || hooks::hasHover);
        h.refreshHz = 30u;
        h.paintPanel = &hooks::dispatchPaintPanel;
#endif
        h.hasPointerEx = hooks::hasPointerEx;
        h.hasKeyEx = hooks::hasKeyEx;
        h.pointer = &hooks::dispatchPointer;
        h.hover = &hooks::dispatchHover;
        h.touchPointer = &hooks::dispatchTouchPointer;
        h.wheel = &hooks::dispatchWheel;
        h.key = &hooks::dispatchKey;
        return h;
    }();
    return kHooks;
}
#else
const CustomPanelHooks &customHooks() noexcept {
    static const CustomPanelHooks kDefault{};
    return kDefault;
}
#endif

} // namespace sfpanel
