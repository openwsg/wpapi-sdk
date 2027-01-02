// Standalone Linux C++17 admission verifier for candidate bundle control-plane,
// offline WP17_ALLOCATE/WP17_SUBMIT transactions, XPst roundtrip & strict old-schema
// rejection, PE embedded schema parity, and GraphicStreamValidator contracts.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#define WSG_CHECK(expr, msg) do { \
    if (!(expr)) { std::fprintf(stderr, "control_admit:%d %s (%s)\n", __LINE__, (msg), #expr); return 1; } \
} while (false)

#include "control_entry.cpp"
#include "proxy_registry.cpp"
#include "proxy_transaction.cpp"
#include "proxy_telemetry.cpp"

extern "C" const unsigned char sfwp_xlmc_start[] = {0}, sfwp_xlmc_end[] = {0};
#ifdef SFWP_HAS_XLAV
extern "C" const unsigned char sfwp_xlav_start[] = {0}, sfwp_xlav_end[] = {0};
#endif

extern "C" int WP_SetProcessActive(void *key, bool on) {
    return sfproxy::withSlot(key, [=](sfproxy::Slot &s) { return s.api().WP_SetProcessActive(&s.h, on); });
}
extern "C" int WP_GetPluginInfo_double(void *key, uint32_t which, double *out, int64_t i) {
    auto *s = sfproxy::find(key);
    if (!s || !out || !s->valid(i)) return SF_INVALID;
    if (which == sfbridge::code("prfs")) {
        *out = sfwp::controls::snap(s->api().descriptor->params[i], unsigned(i), s->physical(int(i), *out));
        return SF_OK;
    }
    return SFWP_UNSUPPORTED;
}

using sfproxy::Slot;
using sfproxy::Control;
#include "proxy_scene.hpp"
#include "sfwp/graphic_stream.hpp"
#if __has_include("sfwp_tier2_assets.inc")
namespace sfwp_admit_tier2 {
#include "sfwp_tier2_assets.inc"
inline bool allow(const char *name, std::size_t len, void *) noexcept {
    if (!name || !len) return false;
    for (const char *a : kAllowedNamedAssets)
        if (a && std::strlen(a) == len && std::memcmp(a, name, len) == 0) return true;
    return false;
}
}
#endif

namespace {

struct MemObj { std::string bytes; };
int assignMem(void *dst, const char *p, uint64_t n) {
    static_cast<MemObj *>(dst)->bytes.assign(p ? p : "", size_t(n));
    return SF_OK;
}
const void *getMemBytes(const void *src) { return static_cast<const MemObj *>(src)->bytes.data(); }
uint64_t getMemLen(const void *src) { return static_cast<const MemObj *>(src)->bytes.size(); }

struct ProbeHost {
    Slot &slot = *sfproxy::cellAt(0);
    sfbridge::Native &n;
    Wp17Buffer packet{};
    SfParams staging{}, delivered{};
    bool failAlloc = false, failSubmit = false;
    int allocates = 0, submits = 0, releases = 0, live = 0;

    ProbeHost() : n(*(slot.native = std::make_unique<sfbridge::Native>())) {
        slot.key.store(this);
        slot.b.api = sfwpInternalTable(SFWP_VERSION, sizeof(SfApi));
        slot.b.outputs = sfproject::maxOutputs;
        slot.b.rateLimit = sfproject::routes[0].maxRate;
        slot.b.assignBytes = &assignMem;
        slot.b.getBytes = &getMemBytes;
        slot.b.getLength = &getMemLen;
        slot.gestures = std::make_unique<sfwp::automation::Gesture[]>(sfwp::N);
        n.family = SF_FAMILY;
        n.kernel = sfproject::routes[0].component;
        n.coefficientWords = int(sizeof(SfParams) / 4u);
        n.stateWords = sfproject::routes[0].states;
        n.located = true;
    }
    ~ProbeHost() { (void)WP_DeleteInstance(this); }

    static int exec(int op, int64_t ref, void *req, void *, void *res) {
        auto &h = *reinterpret_cast<ProbeHost *>(ref);
        if (op == 36) return SF_OK;
        auto *p = static_cast<Wp17Buffer *>(req);
        auto **out = static_cast<Wp17Buffer **>(res);
        if (!p || p->reference != ref) return SF_INVALID;
        if (op == WP17_ALLOCATE) {
            ++h.allocates;
            if (h.failAlloc) return SF_STATE;
            h.packet = *p;
            h.packet.data = &h.staging;
            *out = &h.packet;
            ++h.live;
            return SF_OK;
        }
        if (p != &h.packet || h.live <= 0) return SF_INVALID;
        if (op == WP17_SUBMIT) {
            ++h.submits;
            if (h.failSubmit) return SF_INTERNAL;
            h.delivered = h.staging;
            return SF_OK;
        }
        if (op == WP17_RELEASE) {
            ++h.releases;
            --h.live;
            return SF_OK;
        }
        return SF_INVALID;
    }
};

bool containsBytes(const std::vector<char> &hay, std::string_view needle) {
    if (needle.empty()) return true;
    return std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) != hay.end();
}

} // namespace

int main(int argc, char **argv) {
    WSG_CHECK(argc == 2, "expected path to Win64 control DLL");
    std::ifstream dllStream(argv[1], std::ios::binary);
    WSG_CHECK(dllStream.good(), "unable to open Win64 control DLL");
    const std::vector<char> peBytes((std::istreambuf_iterator<char>(dllStream)), std::istreambuf_iterator<char>());
    WSG_CHECK(peBytes.size() > 1024, "truncated Win64 control DLL");

    // 1. Verify compiled Win64/<Plugin>.dll embeds exact schema fingerprint & plugin identity.
    WSG_CHECK(sfwp::N > 0 && sfwp::N <= 1024, "invalid parameter count");
    WSG_CHECK(containsBytes(peBytes, SF_PLUGIN_NAME), "PE missing SF_PLUGIN_NAME");
    WSG_CHECK(containsBytes(peBytes, SF_PLUGIN_VERSION), "PE missing SF_PLUGIN_VERSION");
    WSG_CHECK(containsBytes(peBytes, sfproject::schemas[sfwp::N - 1]), "PE parameter schema fingerprint drift");
#ifdef SF_RESOURCE_DIGEST
    WSG_CHECK(containsBytes(peBytes, SF_RESOURCE_DIGEST), "PE missing SF_RESOURCE_DIGEST");
#endif
#ifdef SF_STATE_TRAILER
    WSG_CHECK(containsBytes(peBytes, SF_STATE_TRAILER), "PE missing SF_STATE_TRAILER");
#endif

    // 2. Offline control edits + WP17_ALLOCATE / WP17_SUBMIT failure resilience & rebind recovery.
    ProbeHost h;
    WSG_CHECK(h.slot.api().WP_CreateInstance(&h.slot.h) == SF_OK, "WP_CreateInstance");
    WSG_CHECK(sfwpBindTemplate(&h.slot.h, sfbridge::code(sfwp::desc.mono), sfproject::maxOutputs,
                               unsigned(sfproject::routes[0].maxRate)) == SF_OK, "sfwpBindTemplate");
    WSG_CHECK(h.slot.api().WP_InitInstanceData(&h.slot.h) == SF_OK, "WP_InitInstanceData");
    WSG_CHECK(h.slot.api().WP_InitAlg(&h.slot.h) == SF_OK, "WP_InitAlg");
    h.slot.requested = h.slot.prepared = true;

    const auto &p0 = sfwp::desc.params[0];
    const double midPhys = sfwp::controls::snap(p0, 0u, p0.minimum + 0.5 * (p0.maximum - p0.minimum));
    const double altPhys = (midPhys != p0.initial) ? midPhys : sfwp::controls::snap(p0, 0u, p0.maximum);

    // Offline (allocate == nullptr): control mutations must succeed without blocking or crashing.
    WSG_CHECK(h.slot.api().WP_SetControllerValue(&h.slot.h, 0, altPhys) == SF_OK, "offline SetControllerValue");
    h.slot.controlsChanged();
    WSG_CHECK(h.n.coefsDirty, "offline edit must mark coefsDirty");
    {
        Control offlineGuard(&h);
        sfproxy::flushDirtyCoefs(offlineGuard);
    }
    double observed = 0.0;
    WSG_CHECK(h.slot.api().WP_GetParamState(&h.slot.h, 0, &observed) == SF_OK &&
              std::abs(observed - altPhys) <= 1e-6, "offline edit value lost");

    // Hardware bound, but WP17_ALLOCATE fails -> must keep coefsDirty and leak 0 buffers.
    h.n.advanceBinding();
    h.n.reference = reinterpret_cast<int64_t>(&h);
    h.n.allocate = &ProbeHost::exec;
    h.n.markCoefsDirty();
    h.failAlloc = true;
    {
        Control guard(&h);
        sfproxy::flushDirtyCoefs(guard);
    }
    WSG_CHECK(h.allocates >= 1 && h.live == 0 && h.n.coefsDirty, "WP17_ALLOCATE failure handling");

    // WP17_ALLOCATE succeeds, WP17_SUBMIT fails -> must release packet (live == 0) and keep coefsDirty.
    h.failAlloc = false;
    h.failSubmit = true;
    h.n.advanceBinding();
    {
        Control guard(&h);
        sfproxy::flushDirtyCoefs(guard);
    }
    WSG_CHECK(h.submits >= 1 && h.live == 0 && h.n.coefsDirty, "WP17_SUBMIT failure must release buffer");

    // Allocator & submit recover on hardware rebind -> flushDirtyCoefs delivers latest Coefs cleanly.
    h.failSubmit = false;
    h.n.advanceBinding();
    {
        Control guard(&h);
        sfproxy::flushDirtyCoefs(guard);
    }
    WSG_CHECK(!h.n.coefsDirty && h.live == 0 && std::abs(double(h.delivered.values[0]) - altPhys) <= 1e-4,
              "flushDirtyCoefs recovery after offline/submit failure");

    // 3. XPst two-bank roundtrip & strict rejection of outdated/legacy parameter schema.
    WSG_CHECK(h.slot.api().WP_SetMute(&h.slot.h, true) == SF_OK, "WP_SetMute");
    uint64_t xpstSize = 0;
    MemObj xpstMem{};
    WSG_CHECK(sfscene::output(h.slot, &xpstSize, &xpstMem) == SF_OK && xpstSize == xpstMem.bytes.size() && xpstSize > 64,
              "sfscene::output");
    const std::string validXml = xpstMem.bytes;

    // Mutate param 0 and mute flag, then restore valid XPst -> exact roundtrip.
    WSG_CHECK(h.slot.api().WP_SetControllerValue(&h.slot.h, 0, p0.minimum) == SF_OK, "mutate before XPst restore");
    WSG_CHECK(h.slot.api().WP_SetMute(&h.slot.h, false) == SF_OK, "unmute before XPst restore");
    {
        SfBytes okBytes{const_cast<char *>(validXml.data()), validXml.size(), validXml.size()};
        WSG_CHECK(sfscene::restore(h.slot, okBytes) == SF_OK, "sfscene::restore valid XPst");
    }
    WSG_CHECK(h.slot.api().WP_GetParamState(&h.slot.h, 0, &observed) == SF_OK &&
              std::abs(observed - altPhys) <= 1e-5, "XPst parameter roundtrip mismatch");

    // Construct outdated schema XPst (flipped OpenWSGParameterSchema digest), legacy schema-less XPst,
    // NaN parameter XPst, and truncated XPst -> ALL must strictly fail with SF_FORMAT and 0 state mutation!
    std::string staleSchemaXml = validXml;
    const std::string curSchema = sfproject::schemas[sfwp::N - 1];
    const std::string badSchema = std::string(64, curSchema[0] == 'a' ? 'b' : 'a');
    for (size_t pos = 0; (pos = staleSchemaXml.find(curSchema, pos)) != std::string::npos; pos += 64)
        staleSchemaXml.replace(pos, 64, badSchema);

    std::string legacyNoSchemaXml = validXml;
    const std::string openTag = "<OpenWSGParameterSchema>" + curSchema + "</OpenWSGParameterSchema>";
    for (size_t pos = 0; (pos = legacyNoSchemaXml.find(openTag)) != std::string::npos;)
        legacyNoSchemaXml.erase(pos, openTag.size());

    std::string nanParamXml = validXml;
    if (const auto pTag = nanParamXml.find("<Parameters Type=\"RealWorld\">"); pTag != std::string::npos) {
        const size_t valPos = pTag + std::strlen("<Parameters Type=\"RealWorld\">");
        const size_t endVal = nanParamXml.find_first_of(" <", valPos);
        nanParamXml.replace(valPos, endVal - valPos, "NaN");
    }
    const std::string truncatedXml = validXml.substr(0, validXml.size() - 7);

    const std::string *const badCases[] = {&staleSchemaXml, &legacyNoSchemaXml, &nanParamXml, &truncatedXml};
    for (const std::string *bad : badCases) {
        SfBytes badBytes{const_cast<char *>(bad->data()), bad->size(), bad->size()};
        WSG_CHECK(sfscene::restore(h.slot, badBytes) == SF_FORMAT, "malformed/old-schema XPst not rejected");
        double afterBad = 0.0;
        WSG_CHECK(h.slot.api().WP_GetParamState(&h.slot.h, 0, &afterBad) == SF_OK &&
                  std::abs(afterBad - observed) == 0.0, "rejected XPst mutated live parameter");
    }

    // 4. GraphicStreamValidator Tier-0/1/2 stream validation at candidate's GUIXML bounds.
    using namespace sfwp::graphics;
    using namespace sfwp::graphics::fourcc;
    const uint32_t viewW = uint32_t(NativeDescription::bounds.right - NativeDescription::bounds.left);
    const uint32_t viewH = uint32_t(NativeDescription::bounds.bottom - NativeDescription::bounds.top);
    WSG_CHECK(viewW >= 480 && viewW <= 4096 && viewH >= 80 && viewH <= 4096, "invalid GUIXML bounds");
    std::vector<uint32_t> hdr(28, 0u);
    hdr[0] = kBeginStream; hdr[1] = 112u; hdr[6] = viewW; hdr[7] = viewH; hdr[8] = 1u;
    auto gs = hdr;
    int16_t rectPts[8] = {0, 0, int16_t(viewW), 0, int16_t(viewW), int16_t(viewH), 0, int16_t(viewH)};
    uint32_t rectWords[4]{};
    std::memcpy(rectWords, rectPts, sizeof(rectWords));
    gs.insert(gs.end(), {kDataHere, 44u, kTypeInt16, kPurposePoint2D, 8u, 0u, 0u,
                         rectWords[0], rectWords[1], rectWords[2], rectWords[3],
                         kDrawVertices, 48u, kPolygon, kFloatOne, 65535u, 0u, 0u,
                         0u, 0u, kFloatOne, kFloatOne, kFloatOne});
    gs.insert(gs.end(), {kEndStream, 8u});
    ValidationPolicy pol{};
#if __has_include("sfwp_tier2_assets.inc")
    if constexpr (SF_TIER2_ASSET_COUNT > 0u) {
        pol.maxTier = Tier::Tier2_NamedAssets;
        pol.allowNamedAsset = &sfwp_admit_tier2::allow;
    }
#endif
    const GraphicStreamValidator validator{pol};
    WSG_CHECK(validator.validate(reinterpret_cast<const char *>(gs.data()), gs.size() * 4u,
                                 hdr.data(), 112u) == SF_OK, "GraphicStreamValidator valid frame");
    // Raw numeric ePNG must be rejected with SFWP_UNSUPPORTED, and truncated stream with SF_FORMAT.
    auto badPng = hdr;
    badPng.resize(badPng.size() + 14, 0u);
    badPng[28] = kDrawPng; badPng[29] = 56u; badPng[30] = 30000u;
    badPng.insert(badPng.end(), {kEndStream, 8u});
    WSG_CHECK(validator.validate(reinterpret_cast<const char *>(badPng.data()), badPng.size() * 4u,
                                 hdr.data(), 112u) == SFWP_UNSUPPORTED, "raw numeric ePNG must be rejected");
    WSG_CHECK(validator.validate(reinterpret_cast<const char *>(gs.data()), gs.size() * 4u - 4u,
                                 hdr.data(), 112u) == SF_FORMAT, "truncated GraphicStream must be rejected");

    WSG_CHECK(WP_DeleteInstance(&h) == SF_OK && h.live == 0, "WP_DeleteInstance leak check");
    return 0;
}
