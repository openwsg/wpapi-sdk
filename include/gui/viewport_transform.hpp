#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sfwp::gui {

// Layer 1: Unified DPI/viewport coordinate transform shared identically by
// vector rendering (forward) and pointer/touch hit-testing (inverse).
//
// ModeA_HostVectorRaster (default for V17 WaveShell/LV1):
//   Stream coordinates stay in logical units (renderScale == 1.0f) while the
//   host GPU rasterizes float vector commands at physical DPI (hostScale).
// ModeB_ScaledSurface:
//   Stream surface dimensions and vertex coordinates are pre-scaled by
//   renderScale == hostScale. Hit-testing applies the exact inverse so
//   logical control bounds never drift across 100%-250% DPI.
enum class ScaleMode : std::uint8_t {
    ModeA_HostVectorRaster = 0,
    ModeB_ScaledSurface = 1,
};

struct PointF {
    float x = 0.f;
    float y = 0.f;
};

struct RectF {
    float x = 0.f;
    float y = 0.f;
    float w = 0.f;
    float h = 0.f;
};

struct DpiNegotiationState {
    bool hostSupportsDpiScaling = false;
    bool dpiProbed = false;
    bool retinaProbed = false;
    bool eventScaleProbed = false;
    float dpiScaleFactor = 1.f;
    float retinaScaleFactor = 1.f;
    float guiScaleFactor = 1.f;
    float actualScaleFactor = 1.f;
    float eventScaleFactor = 1.f;
    bool actualScaleKnown = false;
    bool guiScaleKnown = false;
    bool hostEventsPreScaled = false;
    ScaleMode scalingMode = ScaleMode::ModeA_HostVectorRaster;
    std::uint32_t lastDpiChangeCount = 0;

    static float sanitize(float s) noexcept {
        if (!std::isfinite(s) || s < 0.25f || s > 8.0f) return 1.f;
        return s;
    }

    void setScalingMode(ScaleMode nextMode) noexcept {
        scalingMode = nextMode;
    }

    ScaleMode effectiveScalingMode() const noexcept {
        return scalingMode;
    }

    void setActualScale(float nextActual) noexcept {
        const float a = sanitize(nextActual);
        if (!actualScaleKnown || a != actualScaleFactor) {
            actualScaleFactor = a;
            actualScaleKnown = true;
            ++lastDpiChangeCount;
        }
    }

    void setGuiScale(float nextGui) noexcept {
        const float g = sanitize(nextGui);
        if (!guiScaleKnown || g != guiScaleFactor) {
            guiScaleFactor = g;
            guiScaleKnown = true;
            ++lastDpiChangeCount;
        }
    }

    float effectiveHostScale() const noexcept {
        if (actualScaleKnown) return sanitize(actualScaleFactor);
        if (guiScaleKnown) return sanitize(guiScaleFactor);
        const float actual = sanitize(actualScaleFactor);
        if (actual != 1.f) return actual;
        const float gui = sanitize(guiScaleFactor);
        if (gui != 1.f) return gui;
        return sanitize(std::max(sanitize(dpiScaleFactor), sanitize(retinaScaleFactor)));
    }

    void recordDpiChange(float nextDpiScale, float nextRetinaScale = 1.f) noexcept {
        const float d = sanitize(nextDpiScale);
        const float r = sanitize(nextRetinaScale);
        if (d != dpiScaleFactor || r != retinaScaleFactor) {
            dpiScaleFactor = d;
            retinaScaleFactor = r;
            ++lastDpiChangeCount;
        }
    }
};

struct ViewportTransform {
    float logicalW = 480.f;
    float logicalH = 320.f;
    float hostScale = 1.f;
    float renderScale = 1.f;
    float eventScale = 1.f;
    float originX = 0.f;
    float originY = 0.f;
    bool hostEventsPreScaled = false;
    ScaleMode mode = ScaleMode::ModeA_HostVectorRaster;

    static constexpr float kMinScale = 0.25f;
    static constexpr float kMaxScale = 8.0f;
    static constexpr std::uint32_t kMaxSurfaceExtent = 16384u;

    static float sanitizeScale(float s) noexcept {
        if (!std::isfinite(s) || s < kMinScale || s > kMaxScale) return 1.f;
        return s;
    }

    static ViewportTransform make(float width,
                                  float height,
                                  float hostScaleFactor = 1.f,
                                  float viewOriginX = 0.f,
                                  float viewOriginY = 0.f,
                                  ScaleMode scaleMode = ScaleMode::ModeA_HostVectorRaster,
                                  float eventScaleFactor = 1.f,
                                  bool eventsPreScaled = false) noexcept {
        ViewportTransform vp{};
        vp.logicalW = (std::isfinite(width) && width > 0.f) ? width : 1.f;
        vp.logicalH = (std::isfinite(height) && height > 0.f) ? height : 1.f;
        vp.hostScale = sanitizeScale(hostScaleFactor);
        vp.mode = scaleMode;
        if (scaleMode == ScaleMode::ModeB_ScaledSurface) {
            const double maxScaleW = double(kMaxSurfaceExtent) / double(vp.logicalW);
            const double maxScaleH = double(kMaxSurfaceExtent) / double(vp.logicalH);
            const float cap = std::max(kMinScale, static_cast<float>(std::min(maxScaleW, maxScaleH)));
            vp.renderScale = std::clamp(vp.hostScale, kMinScale, cap);
            if (vp.renderScale > kMinScale &&
                (double(vp.logicalW) * double(vp.renderScale) > double(kMaxSurfaceExtent) ||
                 double(vp.logicalH) * double(vp.renderScale) > double(kMaxSurfaceExtent))) {
                vp.renderScale = std::max(kMinScale, std::nextafter(vp.renderScale, 0.f));
            }
        } else {
            vp.renderScale = 1.f;
        }
        vp.eventScale = sanitizeScale(eventScaleFactor);
        vp.originX = std::isfinite(viewOriginX) ? viewOriginX : 0.f;
        vp.originY = std::isfinite(viewOriginY) ? viewOriginY : 0.f;
        vp.hostEventsPreScaled = eventsPreScaled;
        return vp;
    }

    static ViewportTransform makeNegotiated(float width,
                                            float height,
                                            const DpiNegotiationState &dpi,
                                            float viewOriginX = 0.f,
                                            float viewOriginY = 0.f) noexcept {
        return makeNegotiated(width, height, dpi, viewOriginX, viewOriginY,
                              dpi.effectiveScalingMode(), 0.f);
    }

    static ViewportTransform makeNegotiated(float width,
                                            float height,
                                            const DpiNegotiationState &dpi,
                                            float viewOriginX,
                                            float viewOriginY,
                                            ScaleMode scaleMode,
                                            float overrideEventScale = 0.f) noexcept {
        // Explicit positive overrideEventScale always takes priority over any
        // cached mouse eventScaleFactor on DpiNegotiationState.
        const float evScale = (std::isfinite(overrideEventScale) && overrideEventScale > 0.f)
                                  ? sanitizeScale(overrideEventScale)
                                  : sanitizeScale(dpi.eventScaleFactor);
        return make(width, height, dpi.effectiveHostScale(), viewOriginX, viewOriginY,
                    scaleMode, evScale, dpi.hostEventsPreScaled);
    }

    bool valid() const noexcept {
        return std::isfinite(logicalW) && logicalW > 0.f &&
               std::isfinite(logicalH) && logicalH > 0.f &&
               std::isfinite(hostScale) && hostScale >= kMinScale && hostScale <= kMaxScale &&
               std::isfinite(renderScale) && renderScale >= kMinScale && renderScale <= kMaxScale &&
               std::isfinite(eventScale) && eventScale >= kMinScale && eventScale <= kMaxScale &&
               std::isfinite(originX) && std::isfinite(originY);
    }

    std::uint32_t surfaceWidth() const noexcept {
        const double scaled = double(logicalW) * double(renderScale);
        if (!std::isfinite(scaled) || scaled <= 1.0) return 1u;
        if (scaled >= double(kMaxSurfaceExtent)) return kMaxSurfaceExtent;
        return static_cast<std::uint32_t>(
            std::clamp<long long>(std::llround(scaled), 1, kMaxSurfaceExtent));
    }

    std::uint32_t surfaceHeight() const noexcept {
        const double scaled = double(logicalH) * double(renderScale);
        if (!std::isfinite(scaled) || scaled <= 1.0) return 1u;
        if (scaled >= double(kMaxSurfaceExtent)) return kMaxSurfaceExtent;
        return static_cast<std::uint32_t>(
            std::clamp<long long>(std::llround(scaled), 1, kMaxSurfaceExtent));
    }

    // Forward transform: logical coordinates -> stream surface coordinates.
    PointF toSurface(float lx, float ly) const noexcept {
        return {lx * renderScale, ly * renderScale};
    }

    RectF toSurfaceRect(float lx, float ly, float lw, float lh) const noexcept {
        return {lx * renderScale, ly * renderScale, lw * renderScale, lh * renderScale};
    }

    float scaleLength(float len) const noexcept {
        return len * renderScale;
    }

    float scaleFontPt(float pt) const noexcept {
        if (!std::isfinite(pt)) return 8.f;
        return std::clamp(pt * renderScale, 8.f, 64.f);
    }

    // Effective event scale divisor for pointer conversion.
    // Binary-verified Waves V17 ABI (WavesLib1_17.3.50 + WaveShell1-WPAPI_2 17.3):
    //   1. WaveShell1 calls WCEventData::ScaleEventData(1.0 / currentViewZoom, false)
    //      and OffsetEventData(event, {-viewOrigin.x, -viewOrigin.y}) BEFORE invoking
    //      WP_DoMouse* / WP_DoMouseWheel* / WP_DragDrop*.
    //   2. GetEventScalingFactor() only records the factor ALREADY applied by the host
    //      (0 callers in WavesLib1, WaveShell1, or eMotion LV1.exe); NEVER divide by it,
    //      because window zoom changes on fullscreen / exit-fullscreen / resize / docked views.
    //   3. Under ModeA_HostVectorRaster (default), return 1.f unless a caller explicitly
    //      opts into hostEventsPreScaled (hostScale divisor for raw window-pixel hosts).
    float effectiveEventScale() const noexcept {
        return (mode == ScaleMode::ModeA_HostVectorRaster && hostEventsPreScaled)
                   ? hostScale
                   : 1.f;
    }

    // Combined divisor mapping host pointer coordinates directly to logical units.
    // ModeB_ScaledSurface: renderScale (== hostScale).
    // ModeA_HostVectorRaster: effectiveEventScale() (1.f by default; hostScale if hostEventsPreScaled).
    float effectivePointerScale() const noexcept {
        return effectiveEventScale() * renderScale;
    }

    // Forward transform to host pointer coordinates (includes view origin and effective event scale).
    PointF toHostEvent(float lx, float ly) const noexcept {
        const float ev = effectiveEventScale();
        return {(lx * renderScale + originX) * ev, (ly * renderScale + originY) * ev};
    }

    // Exact inverse transform: host pointer coordinates -> logical coordinates.
    PointF toLogical(float sx, float sy) const noexcept {
        const float ev = effectiveEventScale();
        return {(sx / ev - originX) / renderScale, (sy / ev - originY) / renderScale};
    }

    // Pure surface-to-logical inverse (without view origin offset).
    PointF surfaceToLogical(float sx, float sy) const noexcept {
        return {sx / renderScale, sy / renderScale};
    }

    // Hit-test in logical space using half-open vertical bounds [ry, ry+rh)
    // so stacked adjacent controls never mis-hit on shared boundaries.
    static bool containsLogical(float lx, float ly,
                                float rx, float ry, float rw, float rh,
                                float padX = 0.f, float padY = 0.f) noexcept {
        if (!std::isfinite(lx) || !std::isfinite(ly) || rw <= 0.f || rh <= 0.f) return false;
        return lx >= rx - padX && lx <= rx + rw + padX &&
               ly >= ry - padY && ly < ry + rh + padY;
    }

    bool hitHostPoint(float hx, float hy,
                      float rx, float ry, float rw, float rh,
                      float padX = 0.f, float padY = 0.f) const noexcept {
        const PointF p = toLogical(hx, hy);
        return containsLogical(p.x, p.y, rx, ry, rw, rh, padX, padY);
    }
};

} // namespace sfwp::gui
