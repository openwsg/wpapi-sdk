// End-to-end multi-TU verification for 4-Layer HiDPI UI, validator fallback,
// WCEventData modifier normalization, view-leave gesture release, DPI 200%->100%
// fallback, touch double-tap bridging, and cross-TU ODR layout invariance.
#include "proxy_view_state.hpp"
#include "proxy_canvas.hpp"
#include "sfwp/graphic_stream.hpp"
#include "sfwp/proxy_extensions.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#define UI_CHECK(expr)                                                               \
    do {                                                                             \
        if (!(expr)) {                                                               \
            std::fprintf(stderr, "test_ui_hidpi:%d failed: %s\n", __LINE__, #expr);  \
            std::exit(1);                                                            \
        }                                                                            \
    } while (false)

extern "C" const unsigned char sfwp_xlmc_start[] = {0}, sfwp_xlmc_end[] = {0};
std::size_t uiTuNativeSize() noexcept;

extern "C" {
int WP_CreateGUI(void *key);
int WP_InitGUI(void *key, bool flag);
int WP_ActivateWindow(void *key, void *target, uint32_t offset);
int WP_ActivateWindowForGui(void *key, const char *name, void *target);
int WP_DeactivateWindow(void *key);
int WP_DisposeGUI(void *key);
int WP_GetDrawInstructionsForGui(void *key, const char *name, void *out);
int WP_GetDrawInstructionsForControl(void *key, uint64_t id, void *out);
int WP_SetPluginValueBinary(void *key, const char *name, const void *data, uint64_t bytes);
int WP_DoIdleAlg(void *key);
int WP_DoMouseDown(void *key, const void *event);
int WP_DoMouseMove(void *key, const void *event);
int WP_DoMouseUp(void *key, const void *event);
int WP_DoTouch(void *key, const void *mem, bool *used);
int WP_DoKeyDown(void *key, const void *event, bool *handled);
}

#ifndef _WIN32
HMODULE GetModuleHandleW(const wchar_t *) {
    static int dummy = 1;
    return &dummy;
}
int GetModuleHandleExW(DWORD, const wchar_t *, HMODULE *out) {
    static int dummy = 1;
    if (out) *out = &dummy;
    return 1;
}
DWORD GetModuleFileNameW(HMODULE, wchar_t *buf, DWORD cap) {
    static const wchar_t kPath[] = L"D:\\Audio\\\u5f20\u4f1f\\ProQ4.bundle\\Contents\\Win64\\ProQ4.dll";
    constexpr DWORD len = static_cast<DWORD>(sizeof(kPath) / sizeof(wchar_t) - 1u);
    if (!buf || cap <= len) return 0;
    std::memcpy(buf, kPath, (len + 1u) * sizeof(wchar_t));
    return len;
}
int WideCharToMultiByte(unsigned, DWORD, const wchar_t *src, int srcLen,
                        char *dst, int dstCap, const char *, int *) {
    std::string utf8;
    for (int i = 0; i < srcLen; ++i) {
        const unsigned cp = static_cast<unsigned>(src[i]);
        if (cp < 0x80u) {
            utf8.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            utf8.push_back(static_cast<char>(0xc0u | (cp >> 6)));
            utf8.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
        } else {
            utf8.push_back(static_cast<char>(0xe0u | (cp >> 12)));
            utf8.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
            utf8.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
        }
    }
    if (!dst || dstCap == 0) return static_cast<int>(utf8.size());
    if (dstCap < static_cast<int>(utf8.size())) return 0;
    std::memcpy(dst, utf8.data(), utf8.size());
    return static_cast<int>(utf8.size());
}
#endif

// Minimal mock WavesLib1 GraphicStream writer + WCEventData runtime for Linux/Win64 testing.
namespace mock_waves {

struct MemObj {
    std::vector<char> bytes;
};

struct Writer {
    MemObj *mem = nullptr;
};

struct StreamScope {
    Writer *writer = nullptr;
};

struct FrameScope {
    Writer *writer = nullptr;
};

struct MockEvent {
    float x = 0.f;
    float y = 0.f;
    double scale = 1.0;
    bool buttons[3]{false, false, false};
    int clickCount = 1;
    // WavesLib1 order: [0]=Ctrl, [1]=Super(Win), [2]=Shift, [3]=Alt
    bool mods[4]{false, false, false, false};
    int wheelAxis = 0;
    int wheelDelta = 0;
    int keyCode = 0;
    char keyChar = '\0';
};

static void appendU32(MemObj &m, std::uint32_t v) {
    char b[4];
    std::memcpy(b, &v, 4);
    m.bytes.insert(m.bytes.end(), b, b + 4);
}

static void appendBytes(MemObj &m, const void *src, std::size_t n) {
    const auto *p = static_cast<const char *>(src);
    m.bytes.insert(m.bytes.end(), p, p + n);
}

static void *memCtor(void *self) {
    return new (self) MemObj();
}
static void memDtor(void *self) {
    static_cast<MemObj *>(self)->~MemObj();
}

static void *writerCtor(void *self, void *mem, std::uint64_t) {
    auto *w = new (self) Writer();
    w->mem = static_cast<MemObj *>(mem);
    w->mem->bytes.clear();
    return w;
}
static void writerDtor(void *self) {
    static_cast<Writer *>(self)->~Writer();
}

static void *streamCtor(void *self, void *writer, const void *header) {
    auto *s = new (self) StreamScope();
    s->writer = static_cast<Writer *>(writer);
    appendBytes(*s->writer->mem, header, 112);
    return s;
}
static void streamDtor(void *self) {
    auto *s = static_cast<StreamScope *>(self);
    appendU32(*s->writer->mem, sfwp::graphics::fourcc::kEndStream);
    appendU32(*s->writer->mem, 8u);
    s->~StreamScope();
}

static void *solid16(void *writer, const unsigned char *rgb, const SfRect *r, bool) {
    auto &m = *static_cast<Writer *>(writer)->mem;
    appendU32(m, sfwp::graphics::fourcc::kDataHere);
    appendU32(m, 44u);
    appendU32(m, sfwp::graphics::fourcc::kTypeInt16);
    appendU32(m, sfwp::graphics::fourcc::kPurposePoint2D);
    appendU32(m, 8u);
    appendU32(m, 0u);
    appendU32(m, 0u);
    const std::int16_t xy[8] = {
        r->left, r->top, r->right, r->top, r->right, r->bottom, r->left, r->bottom
    };
    appendBytes(m, xy, sizeof(xy));
    appendU32(m, sfwp::graphics::fourcc::kDrawVertices);
    appendU32(m, 48u);
    appendU32(m, sfwp::graphics::fourcc::kPolygon);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    appendU32(m, 65535u);
    appendU32(m, 0u);
    const std::uint32_t col = std::uint32_t(rgb[0]) | (std::uint32_t(rgb[1]) << 8) |
                              (std::uint32_t(rgb[2]) << 16) | (std::uint32_t(rgb[3]) << 24);
    appendU32(m, col);
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    return writer;
}

static void *solidF(void *writer, const unsigned char *rgba, const sfpanel::VectorCanvas::FloatRect *r, bool) {
    auto &m = *static_cast<Writer *>(writer)->mem;
    const float xy[8] = {r->left, r->top, r->right, r->top, r->right, r->bottom, r->left, r->bottom};
    appendU32(m, sfwp::graphics::fourcc::kDataHere);
    appendU32(m, 28u + 32u);
    appendU32(m, sfwp::graphics::fourcc::kTypeFloat);
    appendU32(m, sfwp::graphics::fourcc::kPurposePoint2D);
    appendU32(m, 8u);
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendBytes(m, xy, sizeof(xy));
    appendU32(m, sfwp::graphics::fourcc::kDrawVertices);
    appendU32(m, 48u);
    appendU32(m, sfwp::graphics::fourcc::kPolygon);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    appendU32(m, 65535u);
    appendU32(m, 0u);
    const std::uint32_t col = std::uint32_t(rgba[0]) | (std::uint32_t(rgba[1]) << 8) |
                              (std::uint32_t(rgba[2]) << 16) | (std::uint32_t(rgba[3]) << 24);
    appendU32(m, col);
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    appendU32(m, sfwp::graphics::fourcc::kFloatOne);
    return writer;
}

static void *dataFloats(void *writer, const float *pts, std::uint64_t count, int purpose) {
    auto &m = *static_cast<Writer *>(writer)->mem;
    appendU32(m, sfwp::graphics::fourcc::kDataHere);
    appendU32(m, static_cast<std::uint32_t>(28u + 4u * count));
    appendU32(m, sfwp::graphics::fourcc::kTypeFloat);
    appendU32(m, static_cast<std::uint32_t>(purpose));
    appendU32(m, static_cast<std::uint32_t>(count));
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendBytes(m, pts, static_cast<std::size_t>(4u * count));
    return writer;
}

static void *drawVertices(void *writer, const void *paint48) {
    auto &m = *static_cast<Writer *>(writer)->mem;
    appendBytes(m, paint48, 48u);
    return writer;
}

static void *dataBytes(void *writer, const signed char *src, std::uint64_t len, int purpose) {
    auto &m = *static_cast<Writer *>(writer)->mem;
    const std::uint32_t padded = static_cast<std::uint32_t>((len + 3u) & ~3ull);
    appendU32(m, sfwp::graphics::fourcc::kDataHere);
    appendU32(m, 28u + padded);
    appendU32(m, sfwp::graphics::fourcc::kTypeChar);
    appendU32(m, static_cast<std::uint32_t>(purpose));
    appendU32(m, static_cast<std::uint32_t>(len));
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendBytes(m, src, static_cast<std::size_t>(len));
    for (std::uint64_t k = len; k < padded; ++k) m.bytes.push_back('\0');
    return writer;
}

static void *frameCtor(void *self, void *writer, const std::int32_t *trbl, std::int64_t) {
    auto *f = new (self) FrameScope();
    f->writer = static_cast<Writer *>(writer);
    auto &m = *f->writer->mem;
    appendU32(m, sfwp::graphics::fourcc::kBeginFrame);
    appendU32(m, 32u);
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendU32(m, static_cast<std::uint32_t>(trbl[1])); // x
    appendU32(m, static_cast<std::uint32_t>(trbl[0])); // y
    appendU32(m, static_cast<std::uint32_t>(trbl[3] - trbl[1])); // w
    appendU32(m, static_cast<std::uint32_t>(trbl[2] - trbl[0])); // h
    return f;
}

static void frameDtor(void *self) {
    auto *f = static_cast<FrameScope *>(self);
    appendU32(*f->writer->mem, sfwp::graphics::fourcc::kEndFrame);
    appendU32(*f->writer->mem, 8u);
    f->~FrameScope();
}

static void *fontCmd(void *writer, const char *family, int pt, const unsigned char *rgba, int flags) {
    auto &m = *static_cast<Writer *>(writer)->mem;
    appendU32(m, sfwp::graphics::fourcc::kFont);
    appendU32(m, 52u);
    char famBuf[32]{};
    std::strncpy(famBuf, family ? family : "Segoe UI", 31);
    appendBytes(m, famBuf, 32u);
    appendU32(m, static_cast<std::uint32_t>(pt));
    const std::uint32_t col = std::uint32_t(rgba[0]) | (std::uint32_t(rgba[1]) << 8) |
                              (std::uint32_t(rgba[2]) << 16) | (std::uint32_t(rgba[3]) << 24);
    appendU32(m, col);
    appendU32(m, static_cast<std::uint32_t>(flags));
    return writer;
}

static void *drawTextCmd(void *writer, const char *str, std::int64_t, int hAlign, int vAlign) {
    const std::size_t len = std::strlen(str);
    dataBytes(writer, reinterpret_cast<const signed char *>(str), len,
              static_cast<int>(sfwp::graphics::fourcc::kPurposeText));
    auto &m = *static_cast<Writer *>(writer)->mem;
    appendU32(m, sfwp::graphics::fourcc::kDrawText);
    appendU32(m, 24u);
    appendU32(m, 0u);
    appendU32(m, 0u);
    appendU32(m, static_cast<std::uint32_t>(hAlign));
    appendU32(m, static_cast<std::uint32_t>(vAlign));
    return writer;
}

static double evScale(const void *e) { return static_cast<const MockEvent *>(e)->scale; }
static void *evLoc(const void *e, void *out) {
    const auto *ev = static_cast<const MockEvent *>(e);
    float *pt = static_cast<float *>(out);
    pt[0] = ev->x;
    pt[1] = ev->y;
    return out;
}
static bool *evBtns(const void *e) {
    return const_cast<bool *>(static_cast<const MockEvent *>(e)->buttons);
}
static int evClicks(const void *e) { return static_cast<const MockEvent *>(e)->clickCount; }
static void evAllMods(const void *e, bool *dst) {
    const auto *ev = static_cast<const MockEvent *>(e);
    std::memcpy(dst, ev->mods, 4);
    // Simulate future Waves runtime writing extra modifier flags up to 8 slots.
    for (int i = 4; i < 8; ++i) dst[i] = true;
}
static int evWheelAxis(const void *e) { return static_cast<const MockEvent *>(e)->wheelAxis; }
static int evWheelDelta(const void *e) { return static_cast<const MockEvent *>(e)->wheelDelta; }
static int evKeyCode(const void *e) { return static_cast<const MockEvent *>(e)->keyCode; }
static char evKeyChar(const void *e) { return static_cast<const MockEvent *>(e)->keyChar; }

} // namespace mock_waves

FARPROC GetProcAddress(HMODULE, const char *name) {
    if (!name) return nullptr;
    const std::string s(name);
    auto fp = [](auto fn) -> FARPROC {
        FARPROC p = nullptr;
        static_assert(sizeof(p) == sizeof(fn));
        std::memcpy(&p, &fn, sizeof(p));
        return p;
    };
    if (s.find("??0WCStMemObj@Utils@") == 0) return fp(&mock_waves::memCtor);
    if (s.find("??1WCStMemObj@Utils@") == 0) return fp(&mock_waves::memDtor);
    if (s.find("??0WCGraphicStreamBinaryWriter@") == 0) return fp(&mock_waves::writerCtor);
    if (s.find("??1WCGraphicStreamBinaryWriter@") == 0) return fp(&mock_waves::writerDtor);
    if (s.find("??0WCStGSStreamStructWriter@") == 0) return fp(&mock_waves::streamCtor);
    if (s.find("??1WCStGSStreamStructWriter@") == 0) return fp(&mock_waves::streamDtor);
    if (s.find("??0WCStGSFrameStructWriter@") == 0) return fp(&mock_waves::frameCtor);
    if (s.find("??1WCStGSFrameStructWriter@") == 0) return fp(&mock_waves::frameDtor);
    if (s.find("?Font@WCGraphicStreamBinaryWriter@") == 0) return fp(&mock_waves::fontCmd);
    if (s.find("?DrawTheText@WCGraphicStreamBinaryWriter@") == 0) return fp(&mock_waves::drawTextCmd);
    if (s.find("?DrawSolidRect@WCGraphicStreamBinaryWriter@") == 0 && s.find("WURect@F") != std::string::npos)
        return fp(&mock_waves::solid16);
    if (s.find("?DrawSolidRect@WCGraphicStreamBinaryWriter@") == 0 && s.find("WURect@M") != std::string::npos)
        return fp(&mock_waves::solidF);
    if (s.find("?DataHere@WCGraphicStreamBinaryWriter@") == 0 && s.find("PEBM_KH") != std::string::npos)
        return fp(&mock_waves::dataFloats);
    if (s.find("?DataHere@WCGraphicStreamBinaryWriter@") == 0 && s.find("PEBC_KH") != std::string::npos)
        return fp(&mock_waves::dataBytes);
    if (s.find("?DrawVertices@WCGraphicStreamBinaryWriter@") == 0) return fp(&mock_waves::drawVertices);
    if (s.find("?IsHostSupportDPIScaling@") == 0) return reinterpret_cast<FARPROC>(1);
    if (s.find("?SetActualScalingFactor@") == 0) return reinterpret_cast<FARPROC>(1);
    if (s.find("?GetEventScalingFactor@WCEventData@") == 0) return fp(&mock_waves::evScale);
    if (s.find("?GetMouseLocation@WCEventData@") == 0) return fp(&mock_waves::evLoc);
    if (s.find("?GetMouseButtonPressed@WCEventData@") == 0) return fp(&mock_waves::evBtns);
    if (s.find("?GetMouseClickCount@WCEventData@") == 0) return fp(&mock_waves::evClicks);
    if (s.find("?GetAllKeyModifiers@WCEventData@") == 0) return fp(&mock_waves::evAllMods);
    if (s.find("?GetMouseWheelAxis@WCEventData@") == 0) return fp(&mock_waves::evWheelAxis);
    if (s.find("?GetMouseWheelDelta@WCEventData@") == 0) return fp(&mock_waves::evWheelDelta);
    if (s.find("?GetKeyCode@WCEventData@") == 0) return fp(&mock_waves::evKeyCode);
    if (s.find("?GetKeyChar@WCEventData@") == 0) return fp(&mock_waves::evKeyChar);
    return nullptr;
}

#ifdef TEST_CUSTOM_VIEW_MODE
#include "project_view.hpp"
#endif

int main() {
    // 1. Cross-TU ODR invariance: sizeof(sfbridge::Native) must match identically
    //    between proxy_ui.cpp (compiled WITHOUT -I<custom_src>) and lab.cpp / test main!
    UI_CHECK(sizeof(sfbridge::Native) == uiTuNativeSize());

    auto &slot = *sfproxy::cellAt(0);
    slot.native = std::make_unique<sfbridge::Native>();
    auto &n = *slot.native;
    int fakeModule = 1;
    n.lib = reinterpret_cast<HMODULE>(&fakeModule);
    sfwpDpi::initDpiState(n);

    slot.key.store(&slot);
    slot.b.api = sfwpInternalTable(SFWP_VERSION, sizeof(SfApi));
    slot.b.outputs = 2;
    slot.b.assignBytes = [](void *dst, const char *src, std::uint64_t len) -> int {
        auto *v = static_cast<std::vector<char> *>(dst);
        v->assign(src, src + len);
        return 0;
    };
    slot.b.getBytes = [](const void *obj) -> const void * {
        const auto *v = static_cast<const mock_waves::MemObj *>(obj);
        return v->bytes.empty() ? "" : v->bytes.data();
    };
    slot.b.getLength = [](const void *obj) -> std::uint64_t {
        return static_cast<const mock_waves::MemObj *>(obj)->bytes.size();
    };
    slot.gestures = std::make_unique<sfwp::automation::Gesture[]>(slot.api().descriptor->count);
    UI_CHECK(slot.api().WP_CreateInstance(&slot.h) == SF_OK);
    UI_CHECK(sfwpBindTemplate(&slot.h, sfbridge::code("RFBM"), 2, 48000) == SF_OK);
    UI_CHECK(slot.api().WP_InitInstanceData(&slot.h) == SF_OK);
    UI_CHECK(slot.api().WP_InitAlg(&slot.h) == SF_OK);

    // 2. Headless lazy GuiRuntimeState & UTF-8 Chinese Windows RURL resolution ([UI-P1-3], [UI-P2-3]).
    UI_CHECK(n.gui == nullptr);
    {
        std::size_t urlLen = 0;
        const char *url = sfpanel::Typography::resourceUrl(urlLen);
        UI_CHECK(url && urlLen > 0 && std::string(url, urlLen) == "D:\\Audio\\\xe5\xbc\xa0\xe4\xbc\x9f\\ProQ4.bundle");
    }

    // 3. WCEventData modifier bit normalization & mouse-button false-positive fix ([UI-P0-1], [UI-P2-2]).
    {
        mock_waves::MockEvent ev{};
        auto d0 = sfwpDpi::readEventDetails(n.probes, &ev);
        UI_CHECK(!d0.hasButton && d0.button == 0 && d0.hasModifiers && d0.modifiers == 0u);

        ev.mods[2] = true; // WavesLib1 [2] = VK_SHIFT
        auto dShift = sfwpDpi::readEventDetails(n.probes, &ev);
        UI_CHECK(dShift.modifiers == sfbridge::EventDetails::kModShift);

        ev.mods[2] = false;
        ev.mods[0] = true; // WavesLib1 [0] = VK_CONTROL
        auto dCtrl = sfwpDpi::readEventDetails(n.probes, &ev);
        UI_CHECK(dCtrl.modifiers == sfbridge::EventDetails::kModCtrl);

        ev.mods[0] = false;
        ev.mods[3] = true; // WavesLib1 [3] = VK_MENU (Alt)
        auto dAlt = sfwpDpi::readEventDetails(n.probes, &ev);
        UI_CHECK(dAlt.modifiers == sfbridge::EventDetails::kModAlt);

        ev.mods[3] = false;
        ev.mods[1] = true; // WavesLib1 [1] = VK_LWIN/RWIN
        auto dSuper = sfwpDpi::readEventDetails(n.probes, &ev);
        UI_CHECK(dSuper.modifiers == sfbridge::EventDetails::kModSuper);

        ev.buttons[1] = true; // Right click
        auto dRight = sfwpDpi::readEventDetails(n.probes, &ev);
        UI_CHECK(dRight.hasButton && dRight.button == 1);
    }

    UI_CHECK(WP_CreateGUI(&slot) == SF_OK);
    UI_CHECK(WP_InitGUI(&slot, false) == SF_OK);
    int viewTarget = 42;
    UI_CHECK(WP_ActivateWindow(&slot, &viewTarget, 0x00180010u) == SF_OK);
    UI_CHECK(n.originX == 0x10 && n.originY == 0x18);

    // 4. Dual-monitor 200% -> 100% DPI scale fallback ([UI-P1-2]).
    {
        const double s2 = 2.0, s1 = 1.0;
        UI_CHECK(WP_SetPluginValueBinary(&slot, "Primary:GUI_scaling_factor", &s2, sizeof(s2)) == SF_OK);
        UI_CHECK(WP_SetPluginValueBinary(&slot, "Primary:GUI_actual_scaling_factor", &s2, sizeof(s2)) == SF_OK);
        n.dpiState.setScalingMode(sfwp::gui::ScaleMode::ModeB_ScaledSurface);
        sfview::syncDpiStateFromSlot(slot);
        UI_CHECK(sfview::makeViewport(n, 480.f, 320.f).surfaceWidth() == 960u);

        // Dragging window back to 100% monitor sets actualScale = 1.0 while GUI_scaling_factor remains 2.0.
        UI_CHECK(WP_SetPluginValueBinary(&slot, "Primary:GUI_actual_scaling_factor", &s1, sizeof(s1)) == SF_OK);
        sfview::syncDpiStateFromSlot(slot);
        UI_CHECK(sfview::makeViewport(n, 480.f, 320.f).surfaceWidth() == 480u);
        n.dpiState.setScalingMode(sfwp::gui::ScaleMode::ModeA_HostVectorRaster);
    }

#ifdef TEST_CUSTOM_VIEW_MODE
    UI_CHECK(n.customView != nullptr);
    auto &cv = n.view;

    // 5. Fallback on first-frame paint exception -> valid 212-byte dark backdrop stream ([UI-P0-3]).
    std::vector<char> frame1;
    cv.throwOnPaint = true;
    UI_CHECK(WP_GetDrawInstructionsForGui(&slot, "Primary", &frame1) == SF_OK);
    UI_CHECK(frame1.size() == 212u);
    cv.throwOnPaint = false;

    // 6. Single-page GUIXML/1000.xml with custom view native.page = 17 + 9,000-vertex strip ([UI-P0-3], [UI-P0-4]).
    n.page = 17;
    cv.emit9000VertexStrip = true;
    std::vector<char> frame2;
    UI_CHECK(WP_GetDrawInstructionsForGui(&slot, "Primary", &frame2) == SF_OK);
    UI_CHECK(frame2.size() > 72000u);

    // 7. Subsequent paint exception after invalidateViews() preserves last valid frame2 ([UI-P0-3]).
    n.invalidateViews();
    cv.throwOnPaint = true;
    std::vector<char> frame3;
    UI_CHECK(WP_GetDrawInstructionsForGui(&slot, "Primary", &frame3) == SF_OK);
    UI_CHECK(frame3 == frame2);
    cv.throwOnPaint = false;
    cv.emit9000VertexStrip = false;

    // 8. WP_DoIdleAlg + WP_GetDrawInstructionsForGui invokes project::refresh only ONCE per tick ([UI-P1-1]).
    const int beforeRefresh = cv.refreshCount;
    n.invalidateViews();
    (void)WP_DoIdleAlg(&slot);
    UI_CHECK(WP_GetDrawInstructionsForGui(&slot, "Primary", &frame3) == SF_OK);
    UI_CHECK(cv.refreshCount == beforeRefresh + 1);

    // 9. WP_ActivateWindowForGui on same target updates origin without detaching view or wiping cache ([UI-P1-2]).
    const int beforeDetach = cv.detachCount;
    UI_CHECK(WP_ActivateWindowForGui(&slot, "Primary", &viewTarget) == SF_OK);
    UI_CHECK(n.originX == 0 && n.originY == 0 && cv.detachCount == beforeDetach);
    UI_CHECK(!n.gui->panel.bytes.empty());

    // 10. Mouse-leave (-1,-1) during active Solo drag releases Solo at last logical pos & clears hover ([UI-P0-2], [UI-P1-1]).
    {
        mock_waves::MockEvent downEv{};
        downEv.x = 140.f;
        downEv.y = 90.f;
        downEv.buttons[0] = true;
        UI_CHECK(WP_DoMouseDown(&slot, &downEv) == SF_OK);
        UI_CHECK(cv.soloHeld && n.drag == 0);

        mock_waves::MockEvent moveEv{};
        moveEv.x = 210.f;
        moveEv.y = 115.f;
        moveEv.buttons[0] = true;
        UI_CHECK(WP_DoMouseMove(&slot, &moveEv) == SF_OK);
        UI_CHECK(cv.soloHeld && cv.lastX == 210.f && cv.lastY == 115.f);

        mock_waves::MockEvent leaveEv{};
        leaveEv.x = -1.f;
        leaveEv.y = -1.f;
        UI_CHECK(WP_DoMouseMove(&slot, &leaveEv) == SF_OK);
        UI_CHECK(!cv.soloHeld && n.drag == -1);
        UI_CHECK(cv.upX == 210.f && cv.upY == 115.f);
        UI_CHECK(cv.hoverX == -1.f && cv.hoverY == -1.f);
        UI_CHECK(n.gui->panel.dirty);
    }

    // 11. Touch double-tap bridges through pointerEx with clickCount == 2 ([UI-P1-2]).
    {
        auto sendTap = [&](float x, float y) {
            SfProxyTouch touches[2]{};
            touches[0].action = 2u;
            touches[0].contact = 7u;
            touches[0].x = x;
            touches[0].y = y;
            touches[1].action = 4u;
            touches[1].contact = 7u;
            touches[1].x = x;
            touches[1].y = y;
            mock_waves::MemObj pkt;
            pkt.bytes.resize(sizeof(touches));
            std::memcpy(pkt.bytes.data(), touches, sizeof(touches));
            bool used = false;
            UI_CHECK(WP_DoTouch(&slot, &pkt, &used) == SF_OK && used);
        };
        sendTap(100.f, 100.f);
        UI_CHECK(cv.lastDownClicks == 1);
        sendTap(102.f, 101.f);
        UI_CHECK(cv.lastDownClicks == 2);
    }
#else
    // Default panel mode:
    // 12. 4-way LRU partial control cache avoids single-slot thrashing ([UI-P2-1]).
    {
        std::vector<char> c0a, c1a, c0b, c1b;
        UI_CHECK(WP_GetDrawInstructionsForControl(&slot, 0, &c0a) == SF_OK && !c0a.empty());
        UI_CHECK(WP_GetDrawInstructionsForControl(&slot, 1, &c1a) == SF_OK && !c1a.empty());
        UI_CHECK(!n.gui->controlSlots[0].dirty && !n.gui->controlSlots[1].dirty);
        UI_CHECK(WP_GetDrawInstructionsForControl(&slot, 0, &c0b) == SF_OK && c0b == c0a);
        UI_CHECK(WP_GetDrawInstructionsForControl(&slot, 1, &c1b) == SF_OK && c1b == c1a);
    }

    // 13. Unfocused handleKey does not swallow host '+' / '0' shortcuts ([UI-P2-2]).
    {
        n.focus = -1;
        mock_waves::MockEvent keyEv{};
        keyEv.keyChar = '+';
        bool handled = true;
        UI_CHECK(WP_DoKeyDown(&slot, &keyEv, &handled) == SF_OK && !handled);
        n.focus = 0;
        UI_CHECK(WP_DoKeyDown(&slot, &keyEv, &handled) == SF_OK && handled);
    }
#endif

    // 14. WP_DisposeGUI releases the entire GuiRuntimeState back to null ([UI-P1-3]).
    UI_CHECK(WP_DeactivateWindow(&slot) == SF_OK);
    UI_CHECK(WP_DisposeGUI(&slot) == SF_OK);
    UI_CHECK(n.gui == nullptr);

    slot.key.store(nullptr);
    slot.native.reset();
    std::puts("PASS: test_ui_hidpi");
    return 0;
}
