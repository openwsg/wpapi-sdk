#pragma once
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>

// Layer 4: Pure template ControlRenderer + Theme.
// Depends ONLY on the Canvas duck-typed interface (zero WavesLib/Win32 headers).
namespace sfwp::gui {

struct Theme {
    std::uint32_t bgPanel = 0x111b26ffu;
    std::uint32_t bgHeader = 0x22354cffu;
    std::uint32_t bgControl = 0x1d3045ffu;
    std::uint32_t track = 0x394e62ffu;
    std::uint32_t dialFace = 0x253b52ffu;
    std::uint32_t dialTrack = 0x395773ffu;
    std::uint32_t gridLine = 0x2d465effu;
    std::uint32_t crosshair = 0x45637effu;
    std::uint32_t accent = 0x53e2bdffu;
    std::uint32_t highlight = 0xffbb70ffu;
    std::uint32_t thumb = 0xeef5faffu;
    std::uint32_t toggleOff = 0x50667bffu;
    std::uint32_t toggleKnobOn = 0x102334ffu;
    std::uint32_t toggleKnobOff = 0xe2eef7ffu;
    std::uint32_t textBrand = 0x88d5fbffu;
    std::uint32_t textTitle = 0xffffffffu;
    std::uint32_t textLabel = 0xcbd6e4ffu;
    std::uint32_t baseline = 0x5e7589ffu;
};

template <class Canvas>
struct ControlRenderer {
    Theme theme{};

    static constexpr float kPi = 3.14159265358979323846f;
    static constexpr float kKnobStartRad = 0.75f * kPi; // 7:30 o'clock
    static constexpr float kKnobSweepRad = 1.50f * kPi; // 270 degrees clockwise
    static constexpr float kKnobEndRad = kKnobStartRad + kKnobSweepRad;

    explicit ControlRenderer(const Theme &t = {}) noexcept : theme(t) {}

    // Full opaque panel backdrop + header bar.
    // The full-panel opaque box(0, 0, w, h, bg) is ALWAYS the very first command.
    void drawPanelBackdrop(Canvas &c, int width, int height,
                           const char *title, int pageNumber = 0, int pageCount = 1,
                           const char *vendor = nullptr) const {
        c.box(0, 0, width, height, theme.bgPanel >> 8);
        c.box(0, 0, width, 35, theme.bgHeader >> 8);
        const bool showPages = pageCount > 1 && width >= 180;
        char pageBuf[16]{};
        if (showPages)
            std::to_chars(pageBuf, pageBuf + sizeof(pageBuf) - 1, std::max(1, pageNumber));
        if (width < 360) {
            if (showPages) {
                const float titleW = float(width) - 132.f;
                if (titleW >= 24.f) {
                    c.drawText(8.f, 0.f, titleW, 35.f, title ? title : "", 13.f, 0, theme.textTitle);
                }
                c.drawText(float(width - 120), 0.f, 40.f, 35.f, "Prev", 12.f, 1, theme.textBrand);
                c.drawText(float(width - 80), 0.f, 40.f, 35.f, pageBuf, 13.f, 1, theme.textTitle);
                c.drawText(float(width - 40), 0.f, 40.f, 35.f, "Next", 12.f, 1, theme.textBrand);
            } else if (width >= 24) {
                c.drawText(10.f, 0.f, float(width - 20), 35.f, title ? title : "", 14.f, 0, theme.textTitle);
            }
            return;
        }
        if (vendor && vendor[0]) {
            c.drawText(20.f, 0.f, 125.f, 35.f, vendor, 17.f, 0, theme.textBrand);
        }
        if (showPages) {
            c.drawText(156.f, 0.f, float(width - 330), 35.f, title ? title : "", 16.f, 0, theme.textTitle);
            c.drawText(float(width - 168), 0.f, 56.f, 35.f, "Prev", 14.f, 1, theme.textBrand);
            c.drawText(float(width - 112), 0.f, 56.f, 35.f, pageBuf, 15.f, 1, theme.textTitle);
            c.drawText(float(width - 56), 0.f, 56.f, 35.f, "Next", 14.f, 1, theme.textBrand);
        } else {
            c.drawText(156.f, 0.f, float(width - 168), 35.f, title ? title : "", 16.f, 0, theme.textTitle);
        }
    }

    void drawKnob(Canvas &c, float x, float y, float w, float h,
                  float normalized, bool highlighted,
                  const char *label, const char *display) const {
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;
        const bool wide = w >= 260.f;
        const bool compact = w < 86.f;

        c.fillRoundedRect(x, y, w, h, 4.f, theme.bgControl);

        const float cx = compact ? (x + w * 0.5f) : (x + 22.f);
        const float cy = compact ? (y + 12.f) : (y + h * 0.5f);
        const float maxR = std::min({(compact ? 8.5f : 14.f), h * 0.5f - 2.5f, w * 0.5f - 2.5f});
        const float r = std::max(4.f, maxR);

        // Dial disc + outer track arc + active value arc + crisp vector needle
        c.fillCircle(cx, cy, std::max(2.5f, r - 2.f), theme.dialFace);
        c.drawArc(cx, cy, r, kKnobStartRad, kKnobEndRad, 2.2f, theme.dialTrack);
        const float valRad = kKnobStartRad + kKnobSweepRad * norm;
        if (norm > 0.004f) {
            c.drawArc(cx, cy, r, kKnobStartRad, valRad, 2.6f, accent);
        }
        const float needleLen = std::max(2.f, r - 2.2f);
        const float needle[4] = {
            cx + 1.5f * std::cos(valRad), cy + 1.5f * std::sin(valRad),
            cx + needleLen * std::cos(valRad), cy + needleLen * std::sin(valRad)
        };
        c.drawPolyline(needle, 2, 2.0f, accent);
        c.fillCircle(cx, cy, 2.0f, accent);

        if (wide) {
            const float sx = x + 46.f;
            const float avail = w - 54.f;
            const int digits = display ? int(std::strlen(display)) : 0;
            const int letters = label ? int(std::strlen(label)) : 0;
            const bool large = float(12 * (digits + letters + 2)) <= avail;
            const float pt = large ? 16.f : 13.f;
            const float valW = std::min(avail * (2.f / 3.f), std::max(70.f, float(digits * (large ? 11 : 8))));
            c.drawText(sx, y, avail - valW - 6.f, h, label, pt, 0, theme.textLabel);
            c.drawText(x + w - 8.f - valW, y, valW, h, display, pt, 1, accent);
            return;
        }
        const float pad = compact ? 4.f : 42.f;
        const float textW = std::max(8.f, w - pad - 4.f);
        const float pt = (h >= 40.f && !compact) ? 12.f : 10.f;
        if (!compact || h >= 48.f) {
            c.drawText(x + pad, compact ? (y + 23.f) : (y + 3.f), textW, compact ? 12.f : (h * 0.48f),
                       label, pt, 0, theme.textLabel);
        }
        c.drawText(x + pad, compact ? (y + h - 13.f) : (y + h * 0.50f), textW, compact ? 12.f : (h * 0.48f),
                   display, pt, 0, accent);
    }

    void drawToggle(Canvas &c, float x, float y, float w, float h,
                    float normalized, bool highlighted,
                    const char *label, const char *display) const {
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;
        const bool wide = w >= 260.f;
        const bool on = norm > 0.f;

        c.fillRoundedRect(x, y, w, h, 4.f, theme.bgControl);

        if (wide) {
            const float px = x + 7.f;
            const float py = y + h * 0.5f - 8.f;
            c.fillRoundedRect(px, py, 32.f, 16.f, 8.f, on ? accent : theme.toggleOff);
            c.fillCircle(px + 8.f + 16.f * norm, py + 8.f, 5.5f,
                         on ? theme.toggleKnobOn : theme.toggleKnobOff);

            const float sx = x + 46.f;
            const float avail = w - 54.f;
            const int digits = display ? int(std::strlen(display)) : 0;
            const int letters = label ? int(std::strlen(label)) : 0;
            const bool large = float(12 * (digits + letters + 2)) <= avail;
            const float pt = large ? 16.f : 13.f;
            const float valW = std::min(avail * (2.f / 3.f), std::max(70.f, float(digits * (large ? 11 : 8))));
            c.drawText(sx, y, avail - valW - 6.f, h, label, pt, 0, theme.textLabel);
            c.drawText(x + w - 8.f - valW, y, valW, h, display, pt, 1, accent);
            return;
        }
        const float barW = std::max(2.f, w * norm);
        c.fillRoundedRect(x, y + h - 4.f, w, 4.f, 2.f, theme.track);
        c.fillRoundedRect(x, y + h - 4.f, barW, 4.f, 2.f, accent);
        const float textW = std::max(8.f, w - 8.f);
        const float pt = (h >= 40.f) ? 12.f : 10.f;
        c.drawText(x + 4.f, y + 3.f, textW, h * 0.44f, label, pt, 0, theme.textLabel);
        c.drawText(x + 4.f, y + h * 0.46f, textW, h * 0.42f, display, pt, 0, accent);
    }

    void drawSlider(Canvas &c, float x, float y, float w, float h,
                    float normalized, bool highlighted, bool readOnly,
                    const char *label, const char *display) const {
        (void)h;
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;
        const int end = int(std::lround(double(w) * double(norm)));
        const int dispLen = display ? int(std::strlen(display)) : 0;
        const float valW = std::min(w * (2.f / 3.f), std::max(70.f, float(dispLen * 11)));
        const float pt = (w >= 260.f) ? 16.f : 12.f;

        c.drawText(x, y, std::max(1.f, w - valW - 4.f), 23.f, label, pt, 0, theme.textLabel);
        c.drawText(x + w - valW, y, valW, 23.f, display, pt, 1, accent);

        c.fillRoundedRect(x, y + 28.f, w, 5.f, 2.5f, theme.track);
        if (end > 0) {
            c.fillRoundedRect(x, y + 28.f, float(end), 5.f, 2.5f, accent);
        }
        if (!readOnly) {
            // Exact (left - 4 + end, y + 23, 8, 15) thumb box preserved for
            // benchmark_panel.py geometry checks, enhanced with crisp vector center indicator.
            const int tx = int(std::lround(x)) - 4 + end;
            const int ty = int(std::lround(y)) + 23;
            c.box(tx, ty, 8, 15, theme.thumb >> 8);
            const float centerLine[4] = {float(tx + 4), float(ty + 3), float(tx + 4), float(ty + 12)};
            c.drawPolyline(centerLine, 2, 1.2f, theme.bgControl);
        }
    }

    void drawXYMarker(Canvas &c, float x, float y, float w, float h,
                      float normX, float normY, bool highlighted,
                      const char *labelX, const char *dispX,
                      const char *labelY, const char *dispY) const {
        const float nx = std::clamp(std::isfinite(normX) ? normX : 0.f, 0.f, 1.f);
        const float ny = std::clamp(std::isfinite(normY) ? normY : 0.f, 0.f, 1.f);
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;

        c.fillRoundedRect(x, y, w, h, 4.f, theme.bgControl);

        // Subtle 4x4 interior grid
        for (int g = 1; g < 4; ++g) {
            const float frac = float(g) * 0.25f;
            const float vx = x + w * frac;
            const float hy = y + h * frac;
            const float vline[4] = {vx, y + 2.f, vx, y + h - 2.f};
            const float hline[4] = {x + 2.f, hy, x + w - 2.f, hy};
            c.drawPolyline(vline, 2, 1.0f, theme.gridLine);
            c.drawPolyline(hline, 2, 1.0f, theme.gridLine);
        }

        const int ix = int(std::lround(x));
        const int iy = int(std::lround(y));
        const int iw = int(std::lround(w));
        const int ih = int(std::lround(h));
        const int cx = std::clamp(ix + int(std::lround(double(iw) * double(nx))), ix + 4, ix + iw - 5);
        const int cy = std::clamp(iy + ih - int(std::lround(double(ih) * double(ny))), iy + 4, iy + ih - 5);

        const float vCross[4] = {float(cx), y + 1.f, float(cx), y + h - 1.f};
        const float hCross[4] = {x + 1.f, float(cy), x + w - 1.f, float(cy)};
        c.drawPolyline(vCross, 2, 1.0f, theme.crosshair);
        c.drawPolyline(hCross, 2, 1.0f, theme.crosshair);

        const float halfW = std::max(8.f, w * 0.5f - 8.f);
        const float pt = (h >= 96.f && w >= 200.f) ? 12.f : 10.f;
        c.drawText(x + 6.f, y + 4.f, halfW, 14.f, labelX, pt, 0, theme.textLabel);
        c.drawText(x + 6.f, y + 18.f, halfW, 14.f, dispX, pt, 0, accent);
        c.drawText(x + w * 0.5f + 4.f, y + 4.f, halfW, 14.f, labelY, pt, 0, theme.textLabel);
        c.drawText(x + w * 0.5f + 4.f, y + 18.f, halfW, 14.f, dispY, pt, 0, accent);

        // Outer vector ring when strictly inside control bounds (never overlaps sibling rows)
        const float clearance = std::min({float(cx) - x - 1.5f, (x + w) - float(cx) - 1.5f,
                                          float(cy) - y - 1.5f, (y + h) - float(cy) - 1.5f});
        if (clearance >= 7.f) {
            c.drawArc(float(cx), float(cy), std::min(9.f, clearance), 0.f, 2.f * kPi, 1.5f, accent);
        }
        // Core 9x9 marker handle + 3x3 center dot (preserves verify_compound.py marker center check)
        c.box(cx - 4, cy - 4, 9, 9, accent >> 8);
        c.box(cx - 1, cy - 1, 3, 3, theme.bgPanel >> 8);
    }

    // Smooth float vector EQ / Filter response curve with dB baseline grid.
    void drawResponseCurve(Canvas &c, float x, float y, float w, float h,
                           const float *dbValues, unsigned count,
                           float minDb = -36.f, float maxDb = 12.f) const {
        if (!dbValues || count < 2u || w <= 2.f || h <= 2.f || maxDb <= minDb) return;
        const float range = maxDb - minDb;
        auto dbToY = [&](float db) noexcept {
            const float clamped = std::clamp(std::isfinite(db) ? db : 0.f, minDb, maxDb);
            const float frac = (maxDb - clamped) / range;
            return std::clamp(y + frac * h, y + 1.f, y + h - 1.f);
        };

        // Subtle horizontal dB grid + highlighted 0 dB reference line
        const float gridDbs[5] = {6.f, 0.f, -12.f, -24.f, -30.f};
        for (float db : gridDbs) {
            if (db < minDb || db > maxDb) continue;
            const float gy = dbToY(db);
            const float line[4] = {x, gy, x + w, gy};
            c.drawPolyline(line, 2, db == 0.f ? 1.25f : 1.0f,
                           db == 0.f ? theme.baseline : theme.gridLine);
        }
        // Subtle vertical frequency grid
        for (int g = 1; g < 4; ++g) {
            const float gx = x + w * (float(g) * 0.25f);
            const float vline[4] = {gx, y + 1.f, gx, y + h - 1.f};
            c.drawPolyline(vline, 2, 1.0f, theme.gridLine);
        }

        const unsigned n = std::min(count, 512u);
        float pts[2u * 512u]{};
        for (unsigned i = 0; i < n; ++i) {
            const float t = float(i) / float(n - 1u);
            pts[2u * i] = x + w * t;
            pts[2u * i + 1u] = dbToY(dbValues[i]);
        }
        c.drawPolyline(pts, n, 2.0f, theme.accent);
    }

    // Crisp vector Button / RadioButton.
    void drawButton(Canvas &c, float x, float y, float w, float h,
                    float normalized, bool highlighted, bool radio,
                    const char *label, const char *display) const {
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const bool on = norm > 0.f;
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;

        c.fillRoundedRect(x, y, w, h, 5.f, on ? theme.dialFace : theme.bgControl);
        const float border[10] = {
            x + 1.f, y + 1.f,
            x + w - 1.f, y + 1.f,
            x + w - 1.f, y + h - 1.f,
            x + 1.f, y + h - 1.f,
            x + 1.f, y + 1.f
        };
        c.drawPolyline(border, 5, highlighted ? 1.8f : 1.1f, on ? accent : theme.crosshair);

        const float indX = x + 14.f;
        const float indY = y + h * 0.5f;
        if (radio) {
            c.fillCircle(indX, indY, 6.5f, theme.bgPanel);
            c.drawArc(indX, indY, 6.5f, 0.f, 2.f * kPi, 1.5f, on ? accent : theme.toggleOff);
            if (on) c.fillCircle(indX, indY, 3.2f, accent);
        } else {
            c.fillRoundedRect(x + 8.f, indY - 5.f, 12.f, 10.f, 3.f, on ? accent : theme.toggleOff);
        }

        const float sx = x + 28.f;
        const float avail = std::max(8.f, w - 34.f);
        const bool wide = w >= 220.f;
        const float pt = wide ? 14.f : 11.f;
        if (wide) {
            const float valW = std::min(avail * 0.45f, 110.f);
            c.drawText(sx, y, std::max(4.f, avail - valW - 4.f), h, label, pt, 0, theme.textLabel);
            c.drawText(x + w - 6.f - valW, y, valW, h, display, pt, 1, on ? accent : theme.textLabel);
        } else {
            c.drawText(sx, y + 2.f, avail, h * 0.48f, label, pt, 0, theme.textLabel);
            c.drawText(sx, y + h * 0.50f, avail, h * 0.46f, display, pt, 0, on ? accent : theme.textLabel);
        }
    }

    // Crisp vector Popup (0) / TextEntry (1) / DigitDisplay (2) / IncDec (3) / TextKnob (4).
    void drawField(Canvas &c, float x, float y, float w, float h,
                   bool highlighted, int variant,
                   const char *label, const char *display) const {
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;
        const bool inset = (variant == 2 || variant == 1);
        c.fillRoundedRect(x, y, w, h, 4.f, inset ? theme.bgPanel : theme.bgControl);
        const float border[10] = {
            x + 1.f, y + 1.f,
            x + w - 1.f, y + 1.f,
            x + w - 1.f, y + h - 1.f,
            x + 1.f, y + h - 1.f,
            x + 1.f, y + 1.f
        };
        c.drawPolyline(border, 5, highlighted ? 1.8f : 1.1f, highlighted ? theme.highlight : theme.crosshair);

        const float glyphW = (variant == 2) ? 6.f : 26.f;
        const float gx = x + w - glyphW + 4.f;
        const float cy = y + h * 0.5f;
        if (variant == 0 && w >= 48.f) {
            // Popup dropdown chevron
            const float chev[6] = {gx + 2.f, cy - 3.f, gx + 8.f, cy + 3.5f, gx + 14.f, cy - 3.f};
            c.drawPolyline(chev, 3, 1.8f, accent);
        } else if (variant == 1 && w >= 48.f) {
            // TextEntry cursor caret + baseline
            const float caret[4] = {x + w - 10.f, y + 7.f, x + w - 10.f, y + h - 7.f};
            c.drawPolyline(caret, 2, 1.5f, accent);
            const float base[4] = {x + 6.f, y + h - 4.f, x + w - 6.f, y + h - 4.f};
            c.drawPolyline(base, 2, 1.0f, theme.dialTrack);
        } else if (variant == 3 && w >= 56.f) {
            // IncDec '-' and '+' vector glyphs
            const float minus[4] = {gx - 8.f, cy, gx - 1.f, cy};
            const float plusH[4] = {gx + 5.f, cy, gx + 12.f, cy};
            const float plusV[4] = {gx + 8.5f, cy - 3.5f, gx + 8.5f, cy + 3.5f};
            c.drawPolyline(minus, 2, 1.6f, theme.textLabel);
            c.drawPolyline(plusH, 2, 1.6f, accent);
            c.drawPolyline(plusV, 2, 1.6f, accent);
        } else if (variant == 4 && w >= 48.f) {
            // TextKnob bidirectional nudge arrows
            const float leftA[6] = {gx + 4.f, cy - 3.5f, gx, cy, gx + 4.f, cy + 3.5f};
            const float rightA[6] = {gx + 10.f, cy - 3.5f, gx + 14.f, cy, gx + 10.f, cy + 3.5f};
            c.drawPolyline(leftA, 3, 1.4f, accent);
            c.drawPolyline(rightA, 3, 1.4f, accent);
        }

        const float avail = std::max(8.f, w - glyphW - 10.f);
        const bool wide = w >= 220.f;
        const float pt = wide ? 14.f : 11.f;
        if (wide) {
            const float valW = std::min(avail * 0.50f, 130.f);
            c.drawText(x + 8.f, y, std::max(4.f, avail - valW - 4.f), h, label, pt, 0, theme.textLabel);
            c.drawText(x + 8.f + avail - valW, y, valW, h, display, pt, 1, accent);
        } else {
            c.drawText(x + 6.f, y + 2.f, avail, h * 0.46f, label, pt, 0, theme.textLabel);
            c.drawText(x + 6.f, y + h * 0.48f, avail, h * 0.48f, display, pt, 0, accent);
        }
    }

    // Crisp vector VuMeter (multipart=false) and MultipartVuMeter (multipart=true).
    void drawVuMeter(Canvas &c, float x, float y, float w, float h,
                     float normalized, bool highlighted, bool multipart,
                     const char *label, const char *display) const {
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const bool vertical = h > w;
        constexpr std::uint32_t kWarn = 0xffbb70ffu;
        constexpr std::uint32_t kPeak = 0xf25f5cffu;

        c.fillRoundedRect(x, y, w, h, 4.f, theme.bgControl);

        float mx = x + 6.f, my = y + 6.f, mw = std::max(4.f, w - 12.f), mh = std::max(4.f, h - 12.f);
        if (!vertical && h >= 36.f) {
            const float valW = std::min(mw * 0.45f, 90.f);
            const float pt = (w >= 220.f) ? 13.f : 10.f;
            c.drawText(mx, y + 2.f, std::max(4.f, mw - valW - 4.f), 18.f, label, pt, 0, theme.textLabel);
            c.drawText(mx + mw - valW, y + 2.f, valW, 18.f, display, pt, 1, highlighted ? theme.highlight : theme.accent);
            my = y + 22.f;
            mh = std::max(6.f, h - 28.f);
        }

        c.fillRoundedRect(mx, my, mw, mh, 2.f, theme.bgPanel);
        if (multipart) {
            constexpr int kSegs = 12;
            const float gap = 2.f;
            for (int s = 0; s < kSegs; ++s) {
                const float frac = float(s + 1) / float(kSegs);
                const bool lit = norm >= (float(s) / float(kSegs)) + 0.01f;
                const std::uint32_t segCol = !lit ? theme.track
                    : (frac > 0.90f ? kPeak : (frac > 0.70f ? kWarn : theme.accent));
                if (vertical) {
                    const float sh = std::max(1.5f, (mh - gap * float(kSegs + 1)) / float(kSegs));
                    const float sy = my + mh - gap - float(s + 1) * sh - float(s) * gap;
                    c.fillRoundedRect(mx + 2.f, sy, std::max(2.f, mw - 4.f), sh, 1.f, segCol);
                } else {
                    const float sw = std::max(1.5f, (mw - gap * float(kSegs + 1)) / float(kSegs));
                    const float sx = mx + gap + float(s) * (sw + gap);
                    c.fillRoundedRect(sx, my + 2.f, sw, std::max(2.f, mh - 4.f), 1.f, segCol);
                }
            }
        } else if (norm > 0.004f) {
            const std::uint32_t barCol = (norm > 0.90f) ? kPeak : (norm > 0.70f ? kWarn : theme.accent);
            if (vertical) {
                const float bh = std::max(2.f, (mh - 4.f) * norm);
                const float by = my + mh - 2.f - bh;
                c.fillRoundedRect(mx + 2.f, by, std::max(2.f, mw - 4.f), bh, 1.5f, barCol);
                const float peakLine[4] = {mx + 2.f, by, mx + mw - 2.f, by};
                c.drawPolyline(peakLine, 2, 1.5f, theme.thumb);
            } else {
                const float bw = std::max(2.f, (mw - 4.f) * norm);
                c.fillRoundedRect(mx + 2.f, my + 2.f, bw, std::max(2.f, mh - 4.f), 1.5f, barCol);
                const float peakLine[4] = {mx + 2.f + bw, my + 2.f, mx + 2.f + bw, my + mh - 2.f};
                c.drawPolyline(peakLine, 2, 1.5f, theme.thumb);
            }
        }
    }

    // Crisp vector Arc (withMeter=false) and RotationKnobMeter (withMeter=true).
    void drawArcControl(Canvas &c, float x, float y, float w, float h,
                        float normalized, bool highlighted, bool withMeter,
                        const char *label, const char *display) const {
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;
        const bool wide = w >= 220.f;

        c.fillRoundedRect(x, y, w, h, 4.f, theme.bgControl);

        const float cx = wide ? (x + 24.f) : (x + w * 0.5f);
        const float cy = wide ? (y + h * 0.5f) : (y + h * 0.42f);
        const float r = std::max(4.5f, std::min({wide ? 13.f : 11.5f, h * 0.36f - 2.f, w * 0.36f - 2.f}));

        if (withMeter) {
            c.fillCircle(cx, cy, std::max(3.f, r - 3.f), theme.dialFace);
            c.drawArc(cx, cy, r + 2.f, kKnobStartRad, kKnobEndRad, 1.5f, theme.gridLine);
            if (norm > 0.004f) {
                c.drawArc(cx, cy, r + 2.f, kKnobStartRad, kKnobStartRad + kKnobSweepRad * norm, 1.8f, theme.highlight);
            }
        }
        c.drawArc(cx, cy, r, kKnobStartRad, kKnobEndRad, 2.8f, theme.dialTrack);
        const float valRad = kKnobStartRad + kKnobSweepRad * norm;
        if (norm > 0.004f) {
            c.drawArc(cx, cy, r, kKnobStartRad, valRad, 3.0f, accent);
        }
        c.fillCircle(cx + r * std::cos(valRad), cy + r * std::sin(valRad), 2.5f, theme.thumb);

        if (wide) {
            const float sx = x + 48.f;
            const float avail = std::max(8.f, w - 56.f);
            const float valW = std::min(avail * 0.45f, 110.f);
            c.drawText(sx, y, std::max(4.f, avail - valW - 4.f), h, label, 14.f, 0, theme.textLabel);
            c.drawText(x + w - 8.f - valW, y, valW, h, display, 14.f, 1, accent);
        } else {
            c.drawText(x + 4.f, y + h - 14.f, std::max(8.f, w - 8.f), 12.f, display, 10.f, 1, accent);
        }
    }

    // Crisp vector Scroller (horizontal when w >= h, vertical when h > w).
    void drawScroller(Canvas &c, float x, float y, float w, float h,
                      float normalized, bool highlighted,
                      const char *label, const char *display) const {
        const float norm = std::clamp(std::isfinite(normalized) ? normalized : 0.f, 0.f, 1.f);
        const std::uint32_t accent = highlighted ? theme.highlight : theme.accent;
        const bool vertical = h > w;

        c.fillRoundedRect(x, y, w, h, 4.f, theme.bgControl);

        float tx = x + 6.f, ty = y + 6.f, tw = std::max(6.f, w - 12.f), th = std::max(6.f, h - 12.f);
        if (!vertical && h >= 36.f) {
            const float valW = std::min(tw * 0.45f, 90.f);
            const float pt = (w >= 220.f) ? 13.f : 10.f;
            c.drawText(tx, y + 2.f, std::max(4.f, tw - valW - 4.f), 18.f, label, pt, 0, theme.textLabel);
            c.drawText(tx + tw - valW, y + 2.f, valW, 18.f, display, pt, 1, accent);
            ty = y + 23.f;
            th = std::max(8.f, h - 28.f);
        }

        c.fillRoundedRect(tx, ty, tw, th, 4.f, theme.track);
        if (vertical) {
            const float thumbH = std::clamp(th * 0.28f, 12.f, th);
            const float thumbY = ty + (th - thumbH) * (1.f - norm);
            c.fillRoundedRect(tx + 1.f, thumbY, std::max(4.f, tw - 2.f), thumbH, 3.f, accent);
            const float gy = thumbY + thumbH * 0.5f;
            const float grip[4] = {tx + 3.f, gy, tx + tw - 3.f, gy};
            c.drawPolyline(grip, 2, 1.2f, theme.bgPanel);
        } else {
            const float thumbW = std::clamp(tw * 0.24f, 16.f, tw);
            const float thumbX = tx + (tw - thumbW) * norm;
            c.fillRoundedRect(thumbX, ty + 1.f, thumbW, std::max(4.f, th - 2.f), 3.f, accent);
            const float gx = thumbX + thumbW * 0.5f;
            const float grip[4] = {gx, ty + 3.f, gx, ty + th - 3.f};
            c.drawPolyline(grip, 2, 1.2f, theme.bgPanel);
        }
    }
};

} // namespace sfwp::gui
