#pragma once
#include "api.h"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Layer 3: Tiered Whitelist GraphicStreamValidator.
//
// A writer accepting a command does not establish that the mixer has the
// resource owner required to execute it. Only verified, bounded primitives
// within the requested tier are eligible for publication:
//
//   Tier 0 (Core):   int16 solid rects (16in/pnt2 + dVIN/poly) and bounded
//                    text frames (BFRM/font/char/dTXT/EFRM) with allowlisted
//                    clean font families, safe weight/style flags, and valid
//                    printable UTF-8 text.
//   Tier 1 (Vector): float 2D vertex streams (flot/pnt2) + dVIN with verified
//                    WavesLib1 draw methods (Polygon, TriangleStrip,
//                    TriangleFan, LineStrip), verified int16 2-point LineStrip
//                    (DrawLine / DrawArcLine), ClipRect ('cRIN'), and DrawOval
//                    ('Oval'), with strict finite-float checks, surface bounds,
//                    stroke width bounds, and vertex caps.
//                    Enabled by default for all panels & graphs.
//   Tier 2 (Assets): opt-in manifest-verified named PNG assets
//                    (DataHere(char/text) + ePNG(ResID == -100)).
//                    Raw numeric ePNG (ResID != -100 or without verified name)
//                    is ALWAYS rejected with SFWP_UNSUPPORTED.
namespace sfwp::graphics {

enum class Tier : std::uint8_t {
    Tier0_Core = 0,
    Tier1_Vector = 1,
    Tier2_NamedAssets = 2,
};

namespace fourcc {
inline constexpr std::uint32_t kBeginStream = 0x4d545342u;    // 'BSTM'
inline constexpr std::uint32_t kEndStream = 0x4d545345u;      // 'ESTM'
inline constexpr std::uint32_t kBeginFrame = 0x4d524642u;     // 'BFRM'
inline constexpr std::uint32_t kEndFrame = 0x4d524645u;       // 'EFRM'
inline constexpr std::uint32_t kFont = 0x666f6e74u;           // 'font'
inline constexpr std::uint32_t kDrawText = 0x54585464u;       // 'dTXT'
inline constexpr std::uint32_t kDataHere = 0x3e3e3e0du;       // '\r>>>'
inline constexpr std::uint32_t kTypeInt16 = 0x6e693631u;      // '16in'
inline constexpr std::uint32_t kTypeInt8 = 0x746e6938u;       // '8int'
inline constexpr std::uint32_t kTypeFloat = 0x746f6c66u;      // 'flot'
inline constexpr std::uint32_t kTypeChar = 0x72616863u;       // 'char'
inline constexpr std::uint32_t kPurposePoint2D = 0x32746e70u; // 'pnt2'
inline constexpr std::uint32_t kPurposeText = 0x74786574u;    // 'text'
inline constexpr std::uint32_t kPurposeResourceUrl = 0x4c525552u; // 'RURL'
inline constexpr std::uint32_t kDrawVertices = 0x4e495664u;   // 'dVIN'
inline constexpr std::uint32_t kClipRect = 0x4e495263u;       // 'cRIN' (ClipRect)
inline constexpr std::uint32_t kDrawOval = 0x4f76616cu;       // 'Oval' (DrawOval)
inline constexpr std::uint32_t kPolygon = 0x706f6c79u;        // 'poly' (Polygon)
inline constexpr std::uint32_t kTriangleStrip = 0x74726c6eu;  // 'trln' (TriangleStrip)
inline constexpr std::uint32_t kTriangleFan = 0x74726c66u;    // 'trlf' (TriangleFan)
inline constexpr std::uint32_t kLineStrip = 0x73747270u;      // 'strp' (LineStrip)
inline constexpr std::uint32_t kDrawPng = 0x474e5065u;        // 'ePNG'
inline constexpr std::uint32_t kAlignHCenter = 0x68637472u;   // 'hctr' (HCenter)
inline constexpr std::uint32_t kAlignHLeft = 0x686c6674u;     // 'hlft' (Left)
inline constexpr std::uint32_t kAlignHRight = 0x68726974u;    // 'hrit' (Right - verified in WavesLib1)
inline constexpr std::uint32_t kAlignVTop = 0x76746f70u;      // 'vtop' (Top)
inline constexpr std::uint32_t kAlignVCenter = 0x76637472u;   // 'vctr' (VCenter)
inline constexpr std::uint32_t kAlignVBottom = 0x7662746du;   // 'vbtm' (Bottom)
inline constexpr std::uint32_t kFloatOne = 0x3f800000u;       // 1.0f
inline constexpr std::uint32_t kNamedPngResId = 0xffffff9cu;  // int32_t(-100)
} // namespace fourcc

namespace font_flags {
inline constexpr std::uint32_t kNormal = 0u;
inline constexpr std::uint32_t kBold = 1u;
inline constexpr std::uint32_t kItalic = 2u;
inline constexpr std::uint32_t kUnderline = 4u;
inline constexpr std::uint32_t kAllowedMask = kBold | kItalic | kUnderline; // 0x07u
} // namespace font_flags

inline constexpr std::uint64_t kMaxGraphicStreamBytes = 12000000ull;
inline constexpr std::uint32_t kDefaultMaxCommands = 65536u;

struct ValidationPolicy {
    Tier maxTier = Tier::Tier1_Vector;
    std::uint32_t maxFloatVertices = 4096; // max 2D points (8192 floats)
    std::uint32_t maxCommands = kDefaultMaxCommands;
    std::uint64_t maxStreamBytes = kMaxGraphicStreamBytes;
    float minStrokeWidth = 0.25f;
    float maxStrokeWidth = 64.0f;
    bool (*allowNamedAsset)(const char *name, std::size_t length, void *ctx) noexcept = nullptr;
    void *assetContext = nullptr;
};

inline bool allowedFontFamily(const char *buf, std::size_t fieldSize = 32u) noexcept {
    if (!buf || fieldSize == 0u) return false;
    std::size_t len = 0u;
    while (len < fieldSize && buf[len] != '\0') ++len;
    if (len == 0u || len >= fieldSize) return false;
    // Reject path traversal or control chars defensively before matching allowlist.
    for (std::size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(buf[i]);
        if (c < 32u || c > 126u || c == '/' || c == '\\' || c == ':') return false;
    }
    static constexpr const char *kAllowedFamilies[] = {
        "Segoe UI",
        "Arial",
        "Consolas",
        "Inter",
        "Helvetica Neue",
    };
    for (const char *fam : kAllowedFamilies) {
        const std::size_t famLen = std::strlen(fam);
        if (famLen == len && std::memcmp(buf, fam, len) == 0) return true;
    }
    return false;
}

inline bool validUtf8Text(const char *data, std::size_t length) noexcept {
    if (!data || length == 0u) return false;
    std::size_t i = 0u;
    while (i < length) {
        const unsigned char b0 = static_cast<unsigned char>(data[i]);
        if (b0 < 0x80u) {
            // Printable ASCII only: reject control chars < 0x20 and 0x7F DEL.
            if (b0 < 0x20u || b0 == 0x7fu) return false;
            ++i;
            continue;
        }
        if (b0 >= 0xc2u && b0 <= 0xdfu) {
            if (i + 1u >= length) return false;
            const unsigned char b1 = static_cast<unsigned char>(data[i + 1u]);
            if ((b1 & 0xc0u) != 0x80u) return false;
            // Reject C1 control characters U+0080..U+009F.
            if (b0 == 0xc2u && b1 < 0xa0u) return false;
            i += 2u;
            continue;
        }
        if (b0 >= 0xe0u && b0 <= 0xefu) {
            if (i + 2u >= length) return false;
            const unsigned char b1 = static_cast<unsigned char>(data[i + 1u]);
            const unsigned char b2 = static_cast<unsigned char>(data[i + 2u]);
            if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u) return false;
            if (b0 == 0xe0u && b1 < 0xa0u) return false; // overlong
            if (b0 == 0xedu && b1 >= 0xa0u) return false; // UTF-16 surrogates U+D800..U+DFFF
            i += 3u;
            continue;
        }
        if (b0 >= 0xf0u && b0 <= 0xf4u) {
            if (i + 3u >= length) return false;
            const unsigned char b1 = static_cast<unsigned char>(data[i + 1u]);
            const unsigned char b2 = static_cast<unsigned char>(data[i + 2u]);
            const unsigned char b3 = static_cast<unsigned char>(data[i + 3u]);
            if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u || (b3 & 0xc0u) != 0x80u) return false;
            if (b0 == 0xf0u && b1 < 0x90u) return false; // overlong
            if (b0 == 0xf4u && b1 >= 0x90u) return false; // > U+10FFFF
            i += 4u;
            continue;
        }
        return false;
    }
    return true;
}

inline bool validNamedAssetPath(const char *name, std::size_t length) noexcept {
    if (!name || !length || length > 127) return false;
    if (name[0] == '/' || name[0] == '\\') return false;
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 33 || c > 126 || c == '\\' || c == ':') return false;
        if (c == '.' && i + 1 < length && name[i + 1] == '.') return false;
    }
    return true;
}

inline constexpr bool validStreamSize(std::uint64_t size,
                                      std::uint64_t maxBytes = kMaxGraphicStreamBytes) noexcept {
    return size > 120 && size <= maxBytes;
}

inline int validateWithPolicy(const char *p,
                              std::uint64_t size,
                              const void *header,
                              std::size_t headerBytes,
                              const ValidationPolicy &policy,
                              char *owned = nullptr) noexcept {
    constexpr std::uint32_t end[] = {fourcc::kEndStream, 8};
    if (!p || (owned && owned != p) || !header || headerBytes != 112 ||
        !validStreamSize(size, policy.maxStreamBytes) ||
        std::memcmp(p, header, headerBytes) ||
        std::memcmp(p + size - sizeof(end), end, sizeof(end))) {
        return SF_FORMAT;
    }
    auto word = [](const char *src) noexcept {
        std::uint32_t x = 0;
        std::memcpy(&x, src, sizeof(x));
        return x;
    };
    // Both Tier 1 vertex encodings use the same 48-byte paint record.
    auto validPaint = [&](const char *draw, bool lineOnly) noexcept {
        if (word(draw) != fourcc::kDrawVertices || word(draw + 4) != 48u) return false;
        const auto method = word(draw + 8);
        const bool line = method == fourcc::kLineStrip;
        if (!line && (lineOnly || (method != fourcc::kPolygon && method != fourcc::kTriangleStrip &&
                                  method != fourcc::kTriangleFan))) return false;
        float strokeWidth;
        std::memcpy(&strokeWidth, draw + 12, sizeof(strokeWidth));
        constexpr std::uint32_t tail[] = {0, 0, fourcc::kFloatOne, fourcc::kFloatOne, fourcc::kFloatOne};
        return std::isfinite(strokeWidth) && strokeWidth >= policy.minStrokeWidth &&
               strokeWidth <= policy.maxStrokeWidth && word(draw + 16) == 65535u &&
               word(draw + 20) <= (line ? 1u : 0u) && !std::memcmp(draw + 28, tail, sizeof(tail));
    };
    const std::uint32_t streamW = word(p + 24);
    const std::uint32_t streamH = word(p + 28);
    if (word(p) != fourcc::kBeginStream || word(p + 4) != 112 ||
        !streamW || !streamH || streamW > 16384 || streamH > 16384) {
        return SF_FORMAT;
    }

    const float fw = static_cast<float>(streamW);
    const float fh = static_cast<float>(streamH);
    const std::uint64_t stop = size - sizeof(end);
    std::uint32_t commands = 0;

    for (std::uint64_t pos = headerBytes; pos < stop;) {
        if (++commands > policy.maxCommands) return SF_FORMAT;
        const char *op = p + pos;
        const std::uint64_t left = stop - pos;
        if (left < 8) return SF_FORMAT;

        const std::uint32_t opcode = word(op);

        // Raw numeric ePNG is ALWAYS blocked regardless of tier.
        if (opcode == fourcc::kDrawPng) {
            return (left >= 56 && word(op + 4) == 56) ? SFWP_UNSUPPORTED : SF_FORMAT;
        }

        // Tier 1: ClipRect ('cRIN', 24 bytes: opcode, size=24, x, y, w, h).
        if (opcode == fourcc::kClipRect) {
            if (policy.maxTier < Tier::Tier1_Vector) return SF_FORMAT;
            if (left < 24 || word(op + 4) != 24) return SF_FORMAT;
            const std::uint32_t cx = word(op + 8);
            const std::uint32_t cy = word(op + 12);
            const std::uint32_t cw = word(op + 16);
            const std::uint32_t ch = word(op + 20);
            if (!cw || !ch || cx >= streamW || cy >= streamH ||
                cw > streamW - cx || ch > streamH - cy) {
                return SF_FORMAT;
            }
            pos += 24;
            continue;
        }

        // Tier 1: DrawOval ('Oval', 52 bytes, host-verified layout).
        if (opcode == fourcc::kDrawOval) {
            if (policy.maxTier < Tier::Tier1_Vector) return SF_FORMAT;
            if (left < 52 || word(op + 4) != 52) return SF_FORMAT;
            float sweep = 0.f, start = 0.f, strokeWidth = 0.f;
            std::memcpy(&sweep, op + 8, sizeof(sweep));
            std::memcpy(&start, op + 12, sizeof(start));
            std::memcpy(&strokeWidth, op + 16, sizeof(strokeWidth));
            if (!std::isfinite(sweep) || sweep < -360.f || sweep > 360.f || std::abs(sweep) < 1e-4f ||
                !std::isfinite(start) || start < -720.f || start > 720.f ||
                !std::isfinite(strokeWidth) ||
                (strokeWidth != 0.f &&
                 (strokeWidth < policy.minStrokeWidth || strokeWidth > policy.maxStrokeWidth))) {
                return SF_FORMAT;
            }
            if (word(op + 20) != 0u || word(op + 48) != 0u) return SF_FORMAT;
            std::int32_t ox = 0, oy = 0, ow = 0, oh = 0;
            std::memcpy(&ox, op + 24, sizeof(ox));
            std::memcpy(&oy, op + 28, sizeof(oy));
            std::memcpy(&ow, op + 32, sizeof(ow));
            std::memcpy(&oh, op + 36, sizeof(oh));
            const std::uint32_t slices = word(op + 40);
            if (ox < 0 || oy < 0 || ow <= 0 || oh <= 0 ||
                static_cast<std::uint32_t>(ox) >= streamW ||
                static_cast<std::uint32_t>(oy) >= streamH ||
                static_cast<std::uint32_t>(ow) > streamW - static_cast<std::uint32_t>(ox) ||
                static_cast<std::uint32_t>(oh) > streamH - static_cast<std::uint32_t>(oy) ||
                slices < 3u || slices > 256u) {
                return SF_FORMAT;
            }
            pos += 52;
            continue;
        }

        // Tier 0: Resource URL binding (DataHere(8int/char, 'RURL')) required by WaveShell
        // GPU consumer to initialize FrameState[-8] before DrawTheText (dTXT).
        if (opcode == fourcc::kDataHere && left >= 28 &&
            (word(op + 8) == fourcc::kTypeInt8 || word(op + 8) == fourcc::kTypeChar) &&
            word(op + 12) == fourcc::kPurposeResourceUrl) {
            const std::uint32_t length = word(op + 16);
            if (!length || length > 1024 || word(op + 20) || word(op + 24)) return SF_FORMAT;
            const std::uint32_t span = 28u + ((length + 3u) & ~3u);
            if (word(op + 4) != span || left < span) return SF_FORMAT;
            if (!validUtf8Text(op + 28, length)) return SF_FORMAT;
            if (owned) std::memset(owned + pos + 28 + length, 0, span - 28u - length);
            pos += span;
            continue;
        }

        // Tier 2: Named asset (DataHere(char/text) immediately followed by ePNG(ResID == -100)).
        if (opcode == fourcc::kDataHere && left >= 28 &&
            word(op + 8) == fourcc::kTypeChar && word(op + 12) == fourcc::kPurposeText) {
            const std::uint32_t length = word(op + 16);
            if (!length || length > 127 || word(op + 20) || word(op + 24)) return SF_FORMAT;
            const std::uint32_t span = 28u + ((length + 3u) & ~3u);
            if (word(op + 4) != span || left < std::uint64_t(span) + 56u) return SF_FORMAT;
            const char *img = op + span;
            if (word(img) != fourcc::kDrawPng || word(img + 4) != 56) return SF_FORMAT;
            if (word(img + 8) != fourcc::kNamedPngResId) return SFWP_UNSUPPORTED;
            if (policy.maxTier < Tier::Tier2_NamedAssets || !policy.allowNamedAsset) {
                return SFWP_UNSUPPORTED;
            }
            const char *assetName = op + 28;
            if (!validNamedAssetPath(assetName, length)) return SF_FORMAT;
            if (!policy.allowNamedAsset(assetName, length, policy.assetContext)) {
                return SFWP_UNSUPPORTED;
            }
            const std::uint32_t dx = word(img + 12);
            const std::uint32_t dy = word(img + 16);
            const std::uint32_t dw = word(img + 20);
            const std::uint32_t dh = word(img + 24);
            if (dx >= streamW || dy >= streamH || dw > streamW - dx || dh > streamH - dy) {
                return SF_FORMAT;
            }
            if (owned) std::memset(owned + pos + 28 + length, 0, span - 28u - length);
            pos += std::uint64_t(span) + 56u;
            continue;
        }

        // Tier 1: Inline float Point2D vertices + DrawVertices (Polygon / TriangleStrip / TriangleFan / LineStrip).
        if (opcode == fourcc::kDataHere && left >= 28 && word(op + 8) == fourcc::kTypeFloat) {
            if (policy.maxTier < Tier::Tier1_Vector) return SF_FORMAT;
            const std::uint32_t n = word(op + 16);
            const std::uint64_t span = 28u + 4u * std::uint64_t(n);
            if (n < 4 || (n & 1u) || n / 2u > policy.maxFloatVertices ||
                word(op + 12) != fourcc::kPurposePoint2D || word(op + 20) || word(op + 24) ||
                word(op + 4) != span || left < span + 48u || !validPaint(op + span, n == 4)) {
                return SF_FORMAT;
            }
            for (std::uint32_t j = 0; j < n; j += 2) {
                float pt[2]{};
                std::memcpy(pt, op + 28u + 4u * j, sizeof(pt));
                if (!(pt[0] >= 0.f && pt[0] <= fw && pt[1] >= 0.f && pt[1] <= fh)) {
                    return SF_FORMAT;
                }
            }
            pos += span + 48u;
            continue;
        }

        // Tier 1: int16 2-point line segment emitted by DrawLine / DrawArcLine
        // (DataHere(16in/pnt2, 4 int16s) + DrawVertices(dVIN/strp)).
        if (opcode == fourcc::kDataHere && left >= 84 &&
            word(op + 4) == 36u && word(op + 8) == fourcc::kTypeInt16 &&
            word(op + 12) == fourcc::kPurposePoint2D && word(op + 16) == 4u &&
            word(op + 20) == 0u && word(op + 24) == 0u) {
            if (policy.maxTier < Tier::Tier1_Vector) return SF_FORMAT;
            std::int16_t xy[4]{};
            std::memcpy(xy, op + 28, sizeof(xy));
            if (xy[0] < 0 || xy[1] < 0 || xy[2] < 0 || xy[3] < 0 ||
                static_cast<std::uint32_t>(xy[0]) > streamW ||
                static_cast<std::uint32_t>(xy[1]) > streamH ||
                static_cast<std::uint32_t>(xy[2]) > streamW ||
                static_cast<std::uint32_t>(xy[3]) > streamH) {
                return SF_FORMAT;
            }
            if (!validPaint(op + 36, true)) return SF_FORMAT;
            pos += 84;
            continue;
        }

        // Tier 0: Bounded text frame (BFRM + font + char/text + dTXT + EFRM).
        if (opcode == fourcc::kBeginFrame) {
            if (left < 148 || word(op + 4) != 32 || word(op + 8) || word(op + 12)) return SF_FORMAT;
            const std::uint32_t x = word(op + 16);
            const std::uint32_t y = word(op + 20);
            const std::uint32_t width = word(op + 24);
            const std::uint32_t height = word(op + 28);
            if (!width || !height || x >= streamW || y >= streamH ||
                width > streamW - x || height > streamH - y) {
                return SF_FORMAT;
            }
            const char *font = op + 32;
            const std::uint32_t fontFlags = word(font + 48);
            if (word(font) != fourcc::kFont || word(font + 4) != 52 ||
                !allowedFontFamily(font + 8, 32u) ||
                word(font + 40) < 8 || word(font + 40) > 64 ||
                (fontFlags & ~font_flags::kAllowedMask) != 0u) {
                return SF_FORMAT;
            }
            const char *data = font + 52;
            const std::uint32_t length = word(data + 16);
            if (!length || length > 127 || word(data) != fourcc::kDataHere ||
                word(data + 8) != fourcc::kTypeChar || word(data + 12) != fourcc::kPurposeText ||
                word(data + 20) || word(data + 24)) {
                return SF_FORMAT;
            }
            const std::uint32_t span = 28u + ((length + 3u) & ~3u);
            if (word(data + 4) != span || left < 84u + std::uint64_t(span) + 32u) return SF_FORMAT;
            if (!validUtf8Text(data + 28, length)) return SF_FORMAT;
            const char *draw = data + span;
            const std::uint32_t hAlign = word(draw + 16);
            const std::uint32_t vAlign = word(draw + 20);
            const bool okH = (hAlign == fourcc::kAlignHCenter ||
                              hAlign == fourcc::kAlignHLeft ||
                              hAlign == fourcc::kAlignHRight);
            const bool okV = (vAlign == fourcc::kAlignVCenter ||
                              vAlign == fourcc::kAlignVTop ||
                              vAlign == fourcc::kAlignVBottom);
            if (word(draw) != fourcc::kDrawText || word(draw + 4) != 24 ||
                word(draw + 8) || word(draw + 12) ||
                !okH || !okV ||
                word(draw + 24) != fourcc::kEndFrame || word(draw + 28) != 8) {
                return SF_FORMAT;
            }
            if (owned) std::memset(owned + pos + 112 + length, 0, span - 28u - length);
            pos += 84u + std::uint64_t(span) + 32u;
            continue;
        }

        // Tier 0: Solid int16 rectangle (16in/pnt2 + dVIN/poly).
        constexpr std::uint32_t points[] = {
            fourcc::kDataHere, 44, fourcc::kTypeInt16, fourcc::kPurposePoint2D, 8
        };
        constexpr std::uint32_t paint[] = {
            fourcc::kDrawVertices, 48, fourcc::kPolygon
        };
        if (left < 92 || std::memcmp(op, points, sizeof(points)) ||
            word(op + 20) != 0u || word(op + 24) != 0u ||
            std::memcmp(op + 44, paint, sizeof(paint))) {
            return SF_FORMAT;
        }
        std::int16_t xy[8]{};
        std::memcpy(xy, op + 28, sizeof(xy));
        if (xy[0] != xy[6] || xy[1] != xy[3] || xy[2] != xy[4] || xy[5] != xy[7] ||
            xy[0] < 0 || xy[1] < 0 || xy[0] >= xy[2] || xy[1] >= xy[5] ||
            static_cast<std::uint32_t>(xy[2]) > streamW ||
            static_cast<std::uint32_t>(xy[5]) > streamH) {
            return SF_FORMAT;
        }
        pos += 92;
    }
    return SF_OK;
}

struct GraphicStreamValidator {
    ValidationPolicy policy{};

    explicit GraphicStreamValidator(ValidationPolicy p = {}) noexcept : policy(p) {}

    int validate(const char *p,
                 std::uint64_t size,
                 const void *header,
                 std::size_t headerBytes,
                 char *owned = nullptr) const noexcept {
        return validateWithPolicy(p, size, header, headerBytes, policy, owned);
    }
};

// Backwards-compatible entry point. Tier 1 float vector primitives are enabled
// by default for all panels and graphs; pass tier1=false to restrict to Tier 0.
inline int validate(const char *p,
                    std::uint64_t size,
                    const void *header,
                    std::size_t headerBytes,
                    char *owned = nullptr,
                    bool tier1 = true) noexcept {
    ValidationPolicy policy{};
    policy.maxTier = tier1 ? Tier::Tier1_Vector : Tier::Tier0_Core;
    return validateWithPolicy(p, size, header, headerBytes, policy, owned);
}

} // namespace sfwp::graphics
