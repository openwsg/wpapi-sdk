#ifdef SFWP_PROXY
#include "proxy_internal.hpp"

namespace sfwpDpi {

namespace {
RuntimeProbes probe(HMODULE lib) noexcept {
    RuntimeProbes p{};
    if (!lib) return p;
    p.hasIsHostSupportDpiScaling =
        GetProcAddress(lib, "?IsHostSupportDPIScaling@CStandardGUI_X@" SF_TAG "@@QEAA_NXZ") != nullptr;
    p.hasSetActualScalingFactor =
        GetProcAddress(lib, "?SetActualScalingFactor@WCWavesAPI3InstanceProxy@" SF_TAG "@@UEAAHNPEBD@Z") != nullptr;
    p.getDpiScaleFactor = sfbridge::tryResolve<RuntimeProbes::ViewScaleFn>(
        lib, "?GetDPIScaleFactor@PluginViewManager@" SF_TAG "@@YAMQEAUWSPluginView@@@Z");
    p.getRetinaScaleFactor = sfbridge::tryResolve<RuntimeProbes::ViewScaleFn>(
        lib, "?GetRetinaScaleFactor@PluginViewManager@" SF_TAG "@@YAMQEAUWSPluginView@@@Z");
    p.getEventScalingFactor = sfbridge::tryResolve<RuntimeProbes::EventScaleFn>(
        lib, "?GetEventScalingFactor@WCEventData@PluginViewManager@" SF_TAG "@@QEBANXZ");
    p.getMouseLocation = sfbridge::tryResolve<RuntimeProbes::MouseLocationFn>(
        lib, "?GetMouseLocation@WCEventData@PluginViewManager@" SF_TAG "@@QEBA?AV?$WCPoint2D@M@@XZ");
    p.getMouseButtonPressed = sfbridge::tryResolve<RuntimeProbes::MouseButtonFn>(
        lib, "?GetMouseButtonPressed@WCEventData@PluginViewManager@" SF_TAG "@@QEBAPEA_NXZ");
    p.getMouseClickCount = sfbridge::tryResolve<RuntimeProbes::MouseClickCountFn>(
        lib, "?GetMouseClickCount@WCEventData@PluginViewManager@" SF_TAG "@@QEBA?AW4WEClickCount@23@XZ");
    p.getKeyModifiers = sfbridge::tryResolve<RuntimeProbes::KeyModifiersFn>(
        lib, "?GetKeyModifiers@WCEventData@PluginViewManager@" SF_TAG "@@QEBAPEA_NXZ");
    p.getAllKeyModifiers = sfbridge::tryResolve<RuntimeProbes::AllKeyModifiersFn>(
        lib, "?GetAllKeyModifiers@WCEventData@PluginViewManager@" SF_TAG "@@QEBAXQEA_N@Z");
    p.getMouseWheelAxis = sfbridge::tryResolve<RuntimeProbes::MouseWheelAxisFn>(
        lib, "?GetMouseWheelAxis@WCEventData@PluginViewManager@" SF_TAG "@@QEBA?AW4WEMouseWheel@23@XZ");
    p.getMouseWheelDelta = sfbridge::tryResolve<RuntimeProbes::MouseWheelDeltaFn>(
        lib, "?GetMouseWheelDelta@WCEventData@PluginViewManager@" SF_TAG "@@QEBAHXZ");
    p.getKeyCode = sfbridge::tryResolve<RuntimeProbes::KeyCodeFn>(
        lib, "?GetKeyCode@WCEventData@PluginViewManager@" SF_TAG "@@QEBA?AW4WEKeyCode@23@XZ");
    p.getKeyChar = sfbridge::tryResolve<RuntimeProbes::KeyCharFn>(
        lib, "?GetKeyChar@WCEventData@PluginViewManager@" SF_TAG "@@QEBADXZ");
    p.getMidiEventType = sfbridge::tryResolve<RuntimeProbes::MidiTypeFn>(
        lib, "?GetMidiEventType@WCMidiEvent@MIDI@" SF_TAG "@@QEBAIXZ");
    p.getMidiEventDataLength = sfbridge::tryResolve<RuntimeProbes::MidiLenFn>(
        lib, "?GetEventDataLength@WCMidiEvent@MIDI@" SF_TAG "@@QEBA_KXZ");
    p.getMidiEventData = sfbridge::tryResolve<RuntimeProbes::MidiDataFn>(
        lib, "?GetEventData@WCMidiEvent@MIDI@" SF_TAG "@@QEBAPEBEXZ");
    return p;
}

} // namespace

sfbridge::EventDetails readEventDetails(const RuntimeProbes &p, const void *eventData) noexcept {
    sfbridge::EventDetails d{};
    if (!eventData) return d;
    try {
        if (p.getEventScalingFactor) {
            const double raw = p.getEventScalingFactor(eventData);
            d.eventScale = sfwp::gui::ViewportTransform::sanitizeScale(static_cast<float>(raw));
        } else {
            d.eventScale = 1.f;
        }
        if (p.getMouseButtonPressed) {
            if (const bool *btns = p.getMouseButtonPressed(eventData)) {
                d.hasButton = false;
                d.button = 0;
                for (int b = 0; b < 3; ++b) {
                    if (btns[b]) {
                        d.button = b;
                        d.hasButton = true;
                        break;
                    }
                }
            }
        }
        if (p.getMouseClickCount) {
            const int raw = p.getMouseClickCount(eventData);
            d.clickCount = raw > 0 ? raw : 1;
            d.hasClickCount = true;
        }
        // Binary-verified WavesLib1 17.1..17.4 WCEventData::UpdateKeyModifiersStateFromSys:
        //   [0] (+0x90) = VK_CONTROL, [1] (+0x91) = VK_LWIN/VK_RWIN,
        //   [2] (+0x92) = VK_SHIFT,   [3] (+0x93) = VK_MENU (Alt).
        auto packWavesModifiers = [](const bool *m) noexcept -> uint32_t {
            uint32_t mask = 0u;
            if (m[2]) mask |= sfbridge::EventDetails::kModShift;
            if (m[0]) mask |= sfbridge::EventDetails::kModCtrl;
            if (m[3]) mask |= sfbridge::EventDetails::kModAlt;
            if (m[1]) mask |= sfbridge::EventDetails::kModSuper;
            return mask;
        };
        if (p.getAllKeyModifiers) {
            bool mods[16]{};
            p.getAllKeyModifiers(eventData, mods);
            d.modifiers = packWavesModifiers(mods);
            d.hasModifiers = true;
        } else if (p.getKeyModifiers) {
            if (const bool *mods = p.getKeyModifiers(eventData)) {
                d.modifiers = packWavesModifiers(mods);
                d.hasModifiers = true;
            }
        }
        if (p.getMouseWheelAxis) {
            d.wheelAxis = p.getMouseWheelAxis(eventData);
            d.hasWheelAxis = true;
        }
        if (p.getKeyCode) {
            d.keyCode = p.getKeyCode(eventData);
            d.hasKeyCode = true;
        }
    } catch (...) {}
    return d;
}

void initDpiState(sfbridge::Native &n) noexcept {
    n.probes = probe(n.lib);
    const auto &p = n.probes;
    n.dpiState = {};
    n.dpiState.hostSupportsDpiScaling =
        p.hasIsHostSupportDpiScaling && (p.getDpiScaleFactor != nullptr || p.hasSetActualScalingFactor);
    n.dpiState.dpiProbed = (p.getDpiScaleFactor != nullptr);
    n.dpiState.retinaProbed = (p.getRetinaScaleFactor != nullptr);
    n.dpiState.eventScaleProbed = (p.getEventScalingFactor != nullptr);
    n.dpiState.actualScaleFactor =
        sfwp::gui::ViewportTransform::sanitizeScale(static_cast<float>(n.actualScale));
    // Binary-verified Waves V17 ABI (WavesLib1_17.3.50 + WaveShell1-WPAPI_2 17.3):
    // ModeA_HostVectorRaster + hostEventsPreScaled=false keeps clicks exact across
    // floating, fullscreen, exit-fullscreen, resize, and docked rack view transitions.
    n.dpiState.setScalingMode(sfwp::gui::ScaleMode::ModeA_HostVectorRaster);
    n.dpiState.hostEventsPreScaled = false;
}

} // namespace sfwpDpi

#endif // SFWP_PROXY
