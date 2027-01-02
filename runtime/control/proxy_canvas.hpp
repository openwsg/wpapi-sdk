#pragma once
#include "gui/viewport_transform.hpp"
#include "proxy_text.hpp"
#include "sfwp/graphic_stream.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

// Layer 2: VectorCanvas wrapping verified WavesLib1 WCGraphicStreamBinaryWriter
// primitives + ViewportTransform.
//
// Color convention for new vector methods: uint32_t rgba packed as 0xRRGGBBAA
// (helper rgbToRgba(0xRRGGBB, 0xFF)).
// Legacy Panel methods box(..., rgb), label(..., rgb), text(..., rgb), and
// strip(..., argb) retain 100% source compatibility for project_panel.hpp.
namespace sfpanel {

inline constexpr std::uint32_t rgbToRgba(unsigned rgb, std::uint8_t alpha = 0xffu) noexcept {
    return (static_cast<std::uint32_t>(rgb & 0xffffffu) << 8) | static_cast<std::uint32_t>(alpha);
}

struct VectorCanvas : Typography {
    struct FloatRect {
        float top, left, bottom, right;
    };
    struct PixelBounds {
        int x0, y0, x1, y1;
    };
    struct MsvcStringView {
        const char *data;
        std::size_t size;
    };
    struct Point16 {
        std::int16_t x, y;
    };
    struct DrawOvalCmd {
        std::uint32_t opcode = sfwp::graphics::fourcc::kDrawOval;
        std::uint32_t size = 52u;
        float sweepAngle = 360.f;
        float startAngle = 0.f;
        float strokeWidth = 0.f;
        std::uint32_t reserved0 = 0u;
        std::int32_t x = 0;
        std::int32_t y = 0;
        std::int32_t w = 0;
        std::int32_t h = 0;
        std::uint32_t slicesNum = 32u;
        std::uint32_t color = 0xffffffffu;
        std::uint32_t reserved1 = 0u;
    };
    static_assert(sizeof(DrawOvalCmd) == 52);

    enum TextAlign : int {
        AlignLeft = 0,
        AlignCenter = 1,
        AlignRight = 2,
    };

    using Solid16 = void *(*)(void *, const unsigned char *, const SfRect *, bool);
    using SolidF = void *(*)(void *, const unsigned char *, const FloatRect *, bool);
    using InlineFloats = void *(*)(void *, const float *, std::uint64_t, int);
    using Vertices = void *(*)(void *, const void *);
    using ClipRectFn = void *(*)(void *, const SfRect *);
    using DrawLineFn = void *(*)(void *, const unsigned char *, std::uint32_t, std::uint32_t, float, bool, std::uint16_t);
    using DrawArcLineFn = void *(*)(void *, const unsigned char *, double, const SfRect *, float, bool, std::uint16_t);
    using DrawOvalFn = void *(*)(void *, const DrawOvalCmd *);
    using DrawPngScaled = void *(*)(void *, const MsvcStringView *, const SfRect *);
    using DrawPngAtPos = void *(*)(void *, const MsvcStringView *, const Point16 *);

    static std::uint32_t packPoint16(std::int16_t x, std::int16_t y) noexcept {
        const Point16 pt{x, y};
        std::uint32_t packed = 0;
        std::memcpy(&packed, &pt, sizeof(packed));
        return packed;
    }

    void *writer = nullptr;
    Solid16 solid = nullptr;
    SolidF solidF = nullptr;
    InlineFloats points = nullptr;
    Vertices vertices = nullptr;
    ClipRectFn clipRectFn = nullptr;
    DrawLineFn drawLineFn = nullptr;
    DrawArcLineFn drawArcLineFn = nullptr;
    DrawOvalFn drawOvalFn = nullptr;
    DrawPngScaled drawPngScaled = nullptr;
    DrawPngAtPos drawPngAtPos = nullptr;
    sfwp::gui::ViewportTransform viewport{};

    VectorCanvas(void *out, HMODULE lib, const sfwp::gui::ViewportTransform &vp)
        : Typography(out, lib, int(vp.surfaceWidth()), int(vp.surfaceHeight())),
          writer(out),
          solid(sfbridge::resolve<Solid16>(
              lib,
              "?DrawSolidRect@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBVWCRGBAColor@@AEBV?$WURect@F@@_N@Z")),
          solidF(sfbridge::resolve<SolidF>(
              lib,
              "?DrawSolidRect@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBVWCRGBAColor@@AEBV?$WURect@M@@_N@Z")),
          points(sfbridge::resolve<InlineFloats>(
              lib,
              "?DataHere@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@PEBM_KH@Z")),
          vertices(sfbridge::resolve<Vertices>(
              lib,
              "?DrawVertices@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBUSGSDrawVertices@@@Z")),
          clipRectFn(sfbridge::tryResolve<ClipRectFn>(
              lib,
              "?ClipRect@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBV?$WURect@F@@@Z")),
          drawLineFn(sfbridge::tryResolve<DrawLineFn>(
              lib,
              "?DrawLine@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBVWCRGBAColor@@V?$WCPoint2D@F@@1M_NG@Z")),
          drawArcLineFn(sfbridge::tryResolve<DrawArcLineFn>(
              lib,
              "?DrawArcLine@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBVWCRGBAColor@@NAEBV?$WURect@F@@M_NG@Z")),
          drawOvalFn(sfbridge::tryResolve<DrawOvalFn>(
              lib,
              "?DrawOval@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@AEBUSGSDrawOval@@@Z")),
          drawPngScaled(sfbridge::tryResolve<DrawPngScaled>(
              lib,
              "?DrawPNGScaled@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@V?$basic_string_view@DU?$char_traits@D@std@@@std@@AEBV?$WURect@F@@@Z")),
          drawPngAtPos(sfbridge::tryResolve<DrawPngAtPos>(
              lib,
              "?DrawPNGAtPosition@WCGraphicStreamBinaryWriter@" SF_GS_TAG "@@QEAAAEAV12@V?$basic_string_view@DU?$char_traits@D@std@@@std@@AEBV?$WCPoint2D@F@@@Z")),
          viewport(vp) {}

    // Clip before rounding: scaled host coordinates can exceed the range of long.
    static int pixel(float value, int extent) noexcept {
        if (!(value > 0.f)) return 0;
        return value >= float(extent) ? extent : int(std::lround(value));
    }

    PixelBounds bounds(float x, float y, float w, float h) const noexcept {
        const auto r = viewport.toSurfaceRect(x, y, w, h);
        return {pixel(r.x, panelWidth), pixel(r.y, panelHeight),
                pixel(r.x + r.w, panelWidth), pixel(r.y + r.h, panelHeight)};
    }

    static std::uint32_t packGsColor(std::uint32_t rgba) noexcept {
        const std::uint32_t r = (rgba >> 24) & 0xffu;
        const std::uint32_t g = (rgba >> 16) & 0xffu;
        const std::uint32_t b = (rgba >> 8) & 0xffu;
        const std::uint32_t a = rgba & 0xffu;
        return r | (g << 8) | (b << 16) | (a << 24);
    }

    static std::uint32_t floatBits(float v) noexcept {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        return bits;
    }

    void emitVertices(std::uint32_t method4cc,
                      const float *logicalXY,
                      unsigned pointCount,
                      float logicalWidth,
                      std::uint32_t rgba) const {
        if (!logicalXY || !points || !vertices || !std::isfinite(logicalWidth)) return;
        const unsigned minPts = (method4cc == sfwp::graphics::fourcc::kLineStrip) ? 2u : 3u;
        if (pointCount < minPts || pointCount > 4096u) {
            throw std::out_of_range("vector vertex count");
        }
        const float maxX = float(panelWidth);
        const float maxY = float(panelHeight);
        float surfaceBuf[512];
        float *dst = surfaceBuf;
        std::vector<float> heapBuf;
        if (pointCount * 2u > std::size(surfaceBuf)) {
            heapBuf.resize(pointCount * 2u);
            dst = heapBuf.data();
        }
        for (unsigned i = 0; i < pointCount; ++i) {
            const float lx = logicalXY[2u * i];
            const float ly = logicalXY[2u * i + 1u];
            if (!std::isfinite(lx) || !std::isfinite(ly)) {
                throw std::out_of_range("non-finite vertex");
            }
            const auto pt = viewport.toSurface(lx, ly);
            dst[2u * i] = std::clamp(pt.x, 0.f, maxX);
            dst[2u * i + 1u] = std::clamp(pt.y, 0.f, maxY);
        }
        const float sw = std::clamp(viewport.scaleLength(logicalWidth), 0.5f, 32.f);
        const std::uint32_t paint[12] = {
            sfwp::graphics::fourcc::kDrawVertices,
            48u,
            method4cc,
            floatBits(sw),
            65535u,
            0u,
            packGsColor(rgba),
            0u,
            0u,
            sfwp::graphics::fourcc::kFloatOne,
            sfwp::graphics::fourcc::kFloatOne,
            sfwp::graphics::fourcc::kFloatOne,
        };
        points(writer, dst, std::uint64_t(pointCount) * 2u,
               static_cast<int>(sfwp::graphics::fourcc::kPurposePoint2D));
        vertices(writer, paint);
    }

    // Tier 0 solid integer rectangle (required for full-panel background at offset 112
    // and backward-compatible project_panel.hpp calls).
    void box(int x, int y, int w, int h, unsigned rgb) const {
        if (w <= 0 || h <= 0) return;
        unsigned char color[4] = {
            std::uint8_t(rgb >> 16), std::uint8_t(rgb >> 8), std::uint8_t(rgb), 255
        };
        const auto [x0, y0, x1, y1] = bounds(float(x), float(y), float(w), float(h));
        if (x1 <= x0 || y1 <= y0) return;
        SfRect r{std::int16_t(y0), std::int16_t(x0), std::int16_t(y1), std::int16_t(x1)};
        solid(writer, color, &r, true);
    }

    // Tier 1 float solid rectangle using verified DrawSolidRect(WURect<float>).
    void fillRectF(float x, float y, float w, float h, std::uint32_t rgba) const {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
            w <= 0.f || h <= 0.f) {
            return;
        }
        const auto sr = viewport.toSurfaceRect(x, y, w, h);
        const float x0 = std::clamp(sr.x, 0.f, float(panelWidth));
        const float y0 = std::clamp(sr.y, 0.f, float(panelHeight));
        const float x1 = std::clamp(sr.x + sr.w, 0.f, float(panelWidth));
        const float y1 = std::clamp(sr.y + sr.h, 0.f, float(panelHeight));
        if (x1 <= x0 || y1 <= y0) return;
        unsigned char color[4] = {
            std::uint8_t(rgba >> 24), std::uint8_t(rgba >> 16),
            std::uint8_t(rgba >> 8), std::uint8_t(rgba)
        };
        FloatRect r{y0, x0, y1, x1};
        solidF(writer, color, &r, true);
    }

    // Tier 1 crisp vector rounded rectangle (convex Polygon).
    void fillRoundedRect(float x, float y, float w, float h, float radius, std::uint32_t rgba) const {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
            w <= 0.f || h <= 0.f) {
            return;
        }
        const float r = std::clamp(std::isfinite(radius) ? radius : 0.f, 0.f, std::min(w, h) * 0.5f);
        if (r < 0.75f) {
            fillRectF(x, y, w, h, rgba);
            return;
        }
        constexpr unsigned kCornerSegs = 4;
        constexpr float kHalfPi = 1.5707963267948966f;
        float pts[2u * 4u * (kCornerSegs + 1u)]{};
        unsigned n = 0;
        const float corners[4][3] = {
            {x + w - r, y + r,     -kHalfPi},         // top-right: -pi/2 .. 0
            {x + w - r, y + h - r, 0.f},              // bottom-right: 0 .. +pi/2
            {x + r,     y + h - r, kHalfPi},          // bottom-left: +pi/2 .. pi
            {x + r,     y + r,     2.f * kHalfPi},    // top-left: pi .. 3*pi/2
        };
        for (int c = 0; c < 4; ++c) {
            const float cx = corners[c][0];
            const float cy = corners[c][1];
            const float a0 = corners[c][2];
            for (unsigned s = 0; s <= kCornerSegs; ++s) {
                const float a = a0 + (kHalfPi * float(s)) / float(kCornerSegs);
                pts[2u * n] = cx + r * std::cos(a);
                pts[2u * n + 1u] = cy + r * std::sin(a);
                ++n;
            }
        }
        emitVertices(sfwp::graphics::fourcc::kPolygon, pts, n, 1.f, rgba);
    }

    // Tier 1 float vector polyline (verified LineStrip 'strp').
    // Automatically segments > 4096 vertices with 1-vertex continuity so long curves never throw.
    void drawPolyline(const float *xy, unsigned count, float width, std::uint32_t rgba) const {
        if (!xy || count < 2u) return;
        unsigned off = 0u;
        while (off + 1u < count) {
            const unsigned chunk = std::min(4096u, count - off);
            emitVertices(sfwp::graphics::fourcc::kLineStrip, xy + 2u * off, chunk, width, rgba);
            if (off + chunk >= count) break;
            off += 4095u;
        }
    }

    // Tier 1 high-segment float vector arc (screen-space radians: 0=+X, +pi/2=+Y).
    void drawArc(float cx, float cy, float r, float startRad, float endRad,
                 float width, std::uint32_t rgba) const {
        if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(r) || r <= 0.25f ||
            !std::isfinite(startRad) || !std::isfinite(endRad)) {
            return;
        }
        const float sweep = endRad - startRad;
        if (!std::isfinite(sweep) || std::abs(sweep) < 1e-4f) return;
        const unsigned segs = static_cast<unsigned>(
            std::clamp(std::ceil(std::abs(sweep) * r * 0.75f), 16.f, 64.f));
        float pts[2u * 65u]{};
        for (unsigned i = 0; i <= segs; ++i) {
            const float t = float(i) / float(segs);
            const float a = startRad + sweep * t;
            pts[2u * i] = cx + r * std::cos(a);
            pts[2u * i + 1u] = cy + r * std::sin(a);
        }
        drawPolyline(pts, segs + 1u, width, rgba);
    }

    // Tier 1 smooth filled vector circle (verified TriangleFan 'trlf').
    void fillCircle(float cx, float cy, float r, std::uint32_t rgba) const {
        if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(r) || r <= 0.25f) return;
        const unsigned segs = static_cast<unsigned>(
            std::clamp(std::ceil(r * 2.5f), 16.f, 48.f));
        constexpr float kTwoPi = 6.2831853071795865f;
        float pts[2u * 50u]{};
        pts[0] = cx;
        pts[1] = cy;
        for (unsigned i = 0; i <= segs; ++i) {
            const float a = (kTwoPi * float(i)) / float(segs);
            pts[2u * (i + 1u)] = cx + r * std::cos(a);
            pts[2u * (i + 1u) + 1u] = cy + r * std::sin(a);
        }
        emitVertices(sfwp::graphics::fourcc::kTriangleFan, pts, segs + 2u, 1.f, rgba);
    }

    // Tier 1: Host-verified ClipRect ('cRIN'). Restricts subsequent drawing to [x, x+w] x [y, y+h].
    bool clipRect(float x, float y, float w, float h) const {
        if (!writer || !clipRectFn || !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(w) || !std::isfinite(h) || w <= 0.f || h <= 0.f) {
            return false;
        }
        const auto [x0, y0, x1, y1] = bounds(x, y, w, h);
        if (x1 <= x0 || y1 <= y0) return false;
        const SfRect r{std::int16_t(y0), std::int16_t(x0), std::int16_t(y1), std::int16_t(x1)};
        return clipRectFn(writer, &r) == writer;
    }

    // Tier 1: Reset clipping region to the full panel surface.
    bool resetClip() const {
        if (!writer || !clipRectFn || panelWidth <= 0 || panelHeight <= 0) return false;
        const SfRect full{0, 0, std::int16_t(panelHeight), std::int16_t(panelWidth)};
        return clipRectFn(writer, &full) == writer;
    }

    // Tier 1: Host-verified native 2-point line (DrawLine -> DataHere(16in/pnt2,4) + dVIN/strp).
    bool drawLine(float x1, float y1, float x2, float y2,
                  float width, std::uint32_t rgba, bool antiAlias = true) const {
        if (!writer || !drawLineFn ||
            !std::isfinite(x1) || !std::isfinite(y1) ||
            !std::isfinite(x2) || !std::isfinite(y2) || !std::isfinite(width)) {
            return false;
        }
        const auto p1 = viewport.toSurface(x1, y1);
        const auto p2 = viewport.toSurface(x2, y2);
        const int ix1 = pixel(p1.x, panelWidth);
        const int iy1 = pixel(p1.y, panelHeight);
        const int ix2 = pixel(p2.x, panelWidth);
        const int iy2 = pixel(p2.y, panelHeight);
        const float sw = std::clamp(viewport.scaleLength(width), 0.25f, 64.f);
        const unsigned char color[4] = {
            std::uint8_t(rgba >> 24), std::uint8_t(rgba >> 16),
            std::uint8_t(rgba >> 8), std::uint8_t(rgba)
        };
        return drawLineFn(writer, color,
                          packPoint16(std::int16_t(ix1), std::int16_t(iy1)),
                          packPoint16(std::int16_t(ix2), std::int16_t(iy2)),
                          sw, antiAlias, 0xffffu) == writer;
    }

    // Tier 1: Host-verified native radial/meter needle line inside rect
    // (DrawArcLine, angleDeg clockwise from 12 o'clock).
    bool drawArcLine(float x, float y, float w, float h, double angleDeg,
                     float width, std::uint32_t rgba, bool antiAlias = true) const {
        if (!writer || !drawArcLineFn ||
            !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(w) || !std::isfinite(h) || w <= 0.f || h <= 0.f ||
            !std::isfinite(angleDeg) || !std::isfinite(width)) {
            return false;
        }
        const auto [x0, y0, x1, y1] = bounds(x, y, w, h);
        if (x1 <= x0 || y1 <= y0) return false;
        // WavesLib1's DrawArcLine ignores rect height and uses rect width as diameter.
        // Constrain to a centered square inside [x0..x1, y0..y1] so endpoints never escape.
        const int side = std::min(x1 - x0, y1 - y0);
        const int sqX0 = x0 + (x1 - x0 - side) / 2;
        const int sqY0 = y0 + (y1 - y0 - side) / 2;
        const float sw = std::clamp(viewport.scaleLength(width), 0.25f, 64.f);
        const unsigned char color[4] = {
            std::uint8_t(rgba >> 24), std::uint8_t(rgba >> 16),
            std::uint8_t(rgba >> 8), std::uint8_t(rgba)
        };
        const SfRect r{std::int16_t(sqY0), std::int16_t(sqX0),
                       std::int16_t(sqY0 + side), std::int16_t(sqX0 + side)};
        return drawArcLineFn(writer, color, angleDeg, &r, sw, antiAlias, 0xffffu) == writer;
    }

    // Tier 1: Host-verified native DrawOval ('Oval', 52-byte SGSDrawOval).
    // strokeWidth == 0.f requests filled oval; > 0.f requests stroked oval/arc.
    bool drawOval(float x, float y, float w, float h,
                  float startDeg, float sweepDeg, float strokeWidth,
                  std::uint32_t rgba, std::uint32_t slices = 32u) const {
        if (!writer || !drawOvalFn ||
            !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(w) || !std::isfinite(h) || w <= 0.f || h <= 0.f ||
            !std::isfinite(startDeg) || !std::isfinite(sweepDeg) ||
            !std::isfinite(strokeWidth) || std::abs(sweepDeg) < 1e-4f) {
            return false;
        }
        const auto [x0, y0, x1, y1] = bounds(x, y, w, h);
        if (x1 <= x0 || y1 <= y0) return false;
        DrawOvalCmd cmd{};
        cmd.sweepAngle = std::clamp(sweepDeg, -360.f, 360.f);
        cmd.startAngle = std::clamp(startDeg, -720.f, 720.f);
        cmd.strokeWidth = (strokeWidth > 0.f)
                              ? std::clamp(viewport.scaleLength(strokeWidth), 0.25f, 64.f)
                              : 0.f;
        cmd.x = x0;
        cmd.y = y0;
        cmd.w = x1 - x0;
        cmd.h = y1 - y0;
        cmd.slicesNum = std::clamp(slices, 3u, 256u);
        cmd.color = packGsColor(rgba);
        return drawOvalFn(writer, &cmd) == writer;
    }

    // UTF-8-preserving safe text sanitizer + codepoint-boundary truncation (<= 127 bytes).
    // Preserves valid UTF-8 printable symbols (e.g., ±, °, ∞, ×, µ, Ω, CJK) while replacing
    // ASCII control chars (< 0x20 / 0x7F), C1 controls, and malformed UTF-8 bytes with '?'.
    static std::size_t sanitizeUtf8Text(const char *src, char (&dst)[128]) noexcept {
        if (!src) {
            dst[0] = '\0';
            return 0u;
        }
        const std::size_t rawLen = std::strlen(src);
        char cleaned[256]{};
        std::size_t out = 0u;
        std::size_t i = 0u;
        while (i < rawLen && out < 132u) {
            const unsigned char b0 = static_cast<unsigned char>(src[i]);
            if (b0 < 0x80u) {
                cleaned[out++] = (b0 >= 0x20u && b0 <= 0x7eu) ? static_cast<char>(b0) : '?';
                ++i;
                continue;
            }
            std::size_t seqLen = 0u;
            bool ok = false;
            if (b0 >= 0xc2u && b0 <= 0xdfu && i + 1u < rawLen) {
                const unsigned char b1 = static_cast<unsigned char>(src[i + 1u]);
                if ((b1 & 0xc0u) == 0x80u && !(b0 == 0xc2u && b1 < 0xa0u)) {
                    seqLen = 2u;
                    ok = true;
                }
            } else if (b0 >= 0xe0u && b0 <= 0xefu && i + 2u < rawLen) {
                const unsigned char b1 = static_cast<unsigned char>(src[i + 1u]);
                const unsigned char b2 = static_cast<unsigned char>(src[i + 2u]);
                if ((b1 & 0xc0u) == 0x80u && (b2 & 0xc0u) == 0x80u &&
                    !(b0 == 0xe0u && b1 < 0xa0u) && !(b0 == 0xedu && b1 >= 0xa0u)) {
                    seqLen = 3u;
                    ok = true;
                }
            } else if (b0 >= 0xf0u && b0 <= 0xf4u && i + 3u < rawLen) {
                const unsigned char b1 = static_cast<unsigned char>(src[i + 1u]);
                const unsigned char b2 = static_cast<unsigned char>(src[i + 2u]);
                const unsigned char b3 = static_cast<unsigned char>(src[i + 3u]);
                if ((b1 & 0xc0u) == 0x80u && (b2 & 0xc0u) == 0x80u && (b3 & 0xc0u) == 0x80u &&
                    !(b0 == 0xf0u && b1 < 0x90u) && !(b0 == 0xf4u && b1 >= 0x90u)) {
                    seqLen = 4u;
                    ok = true;
                }
            }
            if (ok) {
                if (out + seqLen <= sizeof(cleaned) - 1u) {
                    std::memcpy(cleaned + out, src + i, seqLen);
                    out += seqLen;
                }
                i += seqLen;
            } else {
                cleaned[out++] = '?';
                ++i;
            }
        }
        const bool truncated = (i < rawLen) || (out > 127u);
        if (!truncated) {
            std::memcpy(dst, cleaned, out);
            dst[out] = '\0';
            return out;
        }
        // Back up to a valid UTF-8 codepoint boundary <= 124 bytes before appending "...".
        std::size_t cut = std::min<std::size_t>(out, 124u);
        while (cut > 0u && (static_cast<unsigned char>(cleaned[cut]) & 0xc0u) == 0x80u) {
            --cut;
        }
        std::memcpy(dst, cleaned, cut);
        dst[cut] = '.';
        dst[cut + 1u] = '.';
        dst[cut + 2u] = '.';
        dst[cut + 3u] = '\0';
        return cut + 3u;
    }

    // Safe bounded text draw with ViewportTransform scaling, UTF-8 preservation,
    // Left/Center/Right alignment (hlft/hctr/hrit), font weight flags, and allowlisted families.
    // align: 0 = Left (hlft), 1 = HCenter (hctr), 2 = Right (hrit).
    void drawText(float x, float y, float w, float h, const char *str,
                  float sizePt, int align, std::uint32_t rgba,
                  std::uint32_t weightFlags = 0u,
                  const char *fontFamily = "Segoe UI") const {
        if (!str || !*str || !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(w) || !std::isfinite(h) || w <= 0.f || h <= 0.f) {
            return;
        }
        const auto [x0, y0, x1, y1] = bounds(x, y, w, h);
        if (x1 <= x0 || y1 <= y0) return;

        char safe[128]{};
        if (sanitizeUtf8Text(str, safe) == 0u) return;

        const int pt = int(std::lround(viewport.scaleFontPt(sizePt)));
        const std::uint32_t cleanFlags = weightFlags & sfwp::graphics::font_flags::kAllowedMask;
        const char *fam = (fontFamily && sfwp::graphics::allowedFontFamily(fontFamily, std::strlen(fontFamily) + 1u))
                              ? fontFamily
                              : "Segoe UI";
        const std::uint32_t hAlign = (align == AlignCenter) ? sfwp::graphics::fourcc::kAlignHCenter
                                   : (align == AlignRight)  ? sfwp::graphics::fourcc::kAlignHRight
                                                            : sfwp::graphics::fourcc::kAlignHLeft;
        emitResourceUrlOnce();
        const std::int32_t frameBounds[4] = {y0, x0, y1, x1};
        const unsigned char color[4] = {
            std::uint8_t(rgba >> 24), std::uint8_t(rgba >> 16),
            std::uint8_t(rgba >> 8), std::uint8_t(rgba)
        };
        sfbridge::Object frame;
        if (begin(frame.data, stream, frameBounds, 0) != frame.data) throw std::runtime_error("frame");
        frame.destroy = end;
        if (font(stream, fam, pt, color, int(cleanFlags)) != stream ||
            draw(stream, safe, 0, int(hAlign), int(sfwp::graphics::fourcc::kAlignVCenter)) != stream) {
            throw std::runtime_error("text");
        }
    }

    // Tier 2: Named 2x HiDPI PNG asset rendering.
    // Emits DataHere(char/text, name) + ePNG(ResID == -100) via WavesLib1's
    // DrawPNGScaled(string_view, WURect<short>) or DrawPNGAtPosition(string_view, WCPoint2D<short>).
    // Streams containing Tier-2 commands are published ONLY when allowed by
    // ValidationPolicy (Tier2_NamedAssets + explicit allowlist); raw numeric ePNG remains rejected.
    bool drawNamedAsset(const char *name, float x, float y, float w = 0.f, float h = 0.f) const {
        if (!writer || !name || !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(w) || !std::isfinite(h) || w < 0.f || h < 0.f) {
            return false;
        }
        const std::size_t len = std::strlen(name);
        if (!sfwp::graphics::validNamedAssetPath(name, len)) return false;
        const MsvcStringView sv{name, len};
        if (w > 0.f && h > 0.f) {
            if (!drawPngScaled) return false;
            const auto [x0, y0, x1, y1] = bounds(x, y, w, h);
            if (x1 <= x0 || y1 <= y0) return false;
            emitResourceUrlOnce();
            const SfRect r{std::int16_t(y0), std::int16_t(x0), std::int16_t(y1), std::int16_t(x1)};
            return drawPngScaled(writer, &sv, &r) == writer;
        }
        if (w == 0.f && h == 0.f) {
            if (!drawPngAtPos || panelWidth <= 0 || panelHeight <= 0) return false;
            const auto sp = viewport.toSurface(x, y);
            const int ix = pixel(sp.x, panelWidth - 1);
            const int iy = pixel(sp.y, panelHeight - 1);
            emitResourceUrlOnce();
            const Point16 pt{std::int16_t(ix), std::int16_t(iy)};
            return drawPngAtPos(writer, &sv, &pt) == writer;
        }
        return false;
    }

    // ModeB-safe wrappers matching legacy Typography::label / Typography::text signatures.
    // Under ModeA_HostVectorRaster (renderScale == 1.0f), delegates directly so output stays bit-identical.
    void label(int x, int y, int w, int h, const char *str, int size, unsigned rgb, bool centered = false) const {
        if (viewport.mode == sfwp::gui::ScaleMode::ModeA_HostVectorRaster) {
            Typography::label(x, y, w, h, str, size, rgb, centered);
            return;
        }
        if (!str || !*str || w <= 0 || h <= 0) return;
        if (x < 0 || y < 0 || size < 8 || size > 64 || std::strlen(str) > 127) {
            throw std::out_of_range("text frame");
        }
        const auto [sx, sy, sx1, sy1] = bounds(float(x), float(y), float(w), float(h));
        const int sw = sx1 - sx;
        const int sh = sy1 - sy;
        if (sw <= 0 || sh <= 0) {
            throw std::out_of_range("text frame");
        }
        const int scaledPt = int(std::lround(viewport.scaleFontPt(float(size))));
        Typography::label(sx, sy, sw, sh, str, scaledPt, rgb, centered);
    }

    void text(int x, int y, const char *str, int limit, int zoom, unsigned rgb) const {
        if (viewport.mode == sfwp::gui::ScaleMode::ModeA_HostVectorRaster) {
            Typography::text(x, y, str, limit, zoom, rgb);
            return;
        }
        if (!str || limit < 1 || zoom < 1) return;
        char value[128]{};
        const std::size_t rawLen = std::strlen(str);
        std::size_t n = std::min<std::size_t>({127u, std::size_t(limit), rawLen});
        if (n < rawLen) {
            while (n > 0u && (static_cast<unsigned char>(str[n]) & 0xc0u) == 0x80u) --n;
        }
        if (n == 0u) return;
        std::memcpy(value, str, n);
        const int top = std::max(0, y - (zoom == 1 ? 2 : 4));
        const long long availW = std::llround(double(viewport.logicalW)) - static_cast<long long>(x);
        const long long availH = std::llround(double(viewport.logicalH)) - static_cast<long long>(top);
        const long long rawW = std::min<long long>(limit, 127) * 6LL * std::min<long long>(zoom, 8);
        const long long rawH = (zoom == 1) ? 11LL : 22LL;
        const int w = int(std::clamp<long long>(std::min(availW, rawW), -1, 16384));
        const int h = int(std::clamp<long long>(std::min(availH, rawH), -1, 16384));
        label(x, top, w, h, value, zoom == 1 ? 10 : 16, rgb);
    }

    // Legacy compatibility for custom project_panel.hpp (verify_extensions.py):
    // takes 0xAARRGGBB color and emits TriangleStrip ('trln').
    // Automatically segments at 4094-vertex even steps (sharing 2 stitch vertices)
    // to preserve exact triangle-strip winding parity without throwing out_of_range.
    void strip(const float *xy, unsigned count, unsigned argbColor) const {
        if (!xy || count < 3u) return;
        const std::uint32_t rgba =
            ((argbColor & 0x00ffffffu) << 8) | ((argbColor >> 24) & 0xffu);
        unsigned off = 0u;
        while (off + 2u < count) {
            const unsigned chunk = std::min(4096u, count - off);
            emitVertices(sfwp::graphics::fourcc::kTriangleStrip, xy + 2u * off, chunk, 1.f, rgba);
            if (off + chunk >= count) break;
            off += 4094u;
        }
    }
};

// Source-compatible alias so project_panel.hpp sees Panel with all legacy + vector methods.
using Panel = VectorCanvas;

} // namespace sfpanel
