// Standalone: g++ -std=c++17 -Iinclude tests/test_control_quality.cpp -o test_control_quality
#include "gui/control_renderer.hpp"
#include "gui/viewport_transform.hpp"
#include "sfwp/automation.hpp"
#include "sfwp/block.hpp"
#include "sfwp/graphic_stream.hpp"
#include "sfwp/meter_bus.hpp"
#include "sfwp/mini_json.hpp"
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

static void verify(bool ok, const char *expr, int line) {
    if (!ok) {
        std::fprintf(stderr, "test_control_quality:%d failed: %s\n", line, expr);
        std::exit(1);
    }
}
#define check(expr) verify((expr), #expr, __LINE__)

static void test_serialization() {
    using Json = sfwp::MiniJson;
    auto parse = [](std::string_view s) { return Json::parse(s.data(), s.data() + s.size()); };
    for (const char *s : {"NaN", "Infinity", "1e999", "1e-999", "1e+", "[1,", R"({"a":1)",
                          R"("\uD800")", "18446744073709551616", "-9223372036854775809"})
        check(parse(s).is_discarded());
    check(parse("18446744073709551615").get<uint64_t>() == UINT64_MAX);
    check(parse("-9223372036854775808").get<int64_t>() == INT64_MIN);
    check(Json(std::numeric_limits<double>::quiet_NaN()).dump() == "null");
    for (double x : {0.1, std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max()})
        check(parse(Json(x).dump()).get<double>() == x);

    using namespace sfwp::graphics;
    using namespace sfwp::graphics::fourcc;
    std::vector<uint32_t> header(28);
    header[0] = kBeginStream; header[1] = 112; header[6] = header[7] = 64;
    auto stream = header;
    ValidationPolicy policy;
    auto validateStream = [&] {
        return validateWithPolicy(reinterpret_cast<const char *>(stream.data()), stream.size() * 4,
                                  header.data(), 112, policy);
    };
    // Both vertex formats use a dVIN/LineStrip paint record.
    for (bool fp : {false, true}) {
        stream = header;
        stream.insert(stream.end(), {kDataHere, fp ? 44u : 36u, fp ? kTypeFloat : kTypeInt16,
                                     kPurposePoint2D, 4, 0, 0, 0, 0});
        if (fp) stream.insert(stream.end(), {kFloatOne, kFloatOne});
        const size_t draw = stream.size();
        stream.insert(stream.end(), {kDrawVertices, 48, kLineStrip, kFloatOne, 65535, 1, 0,
                                     0, 0, kFloatOne, kFloatOne, kFloatOne, kEndStream, 8});
        check(validateStream() == SF_OK);
        if (fp) {
            policy.maxFloatVertices = 1;
            check(validateStream() == SF_FORMAT);
            policy.maxFloatVertices = 1u << 31;
            check(validateStream() == SF_OK);
            stream[draw - 1] = 0x7fc00000u; // NaN coordinate
            check(validateStream() == SF_FORMAT);
            stream[draw - 1] = kFloatOne;
        }
        stream[draw + 3] = 0x7fc00000u; // NaN stroke
        check(validateStream() == SF_FORMAT);
        stream[draw + 3] = kFloatOne;
        stream.erase(stream.end() - 3); // truncated paint before an intact trailer
        check(validateStream() == SF_FORMAT);
    }
    // 59,999 x 200 bytes + 80 bytes of RURL records + header (112) and trailer (8) == 12,000,000 bytes.
    check(ValidationPolicy{}.maxCommands == 65536u &&
          ValidationPolicy{}.maxStreamBytes == 12000000ull &&
          validStreamSize(12000000ull) && !validStreamSize(12000001ull));
    stream = header;
    stream.reserve(3000002);
    auto addUrl = [&](unsigned length) {
        stream.insert(stream.end(), {kDataHere, 28 + length, kTypeChar, kPurposeResourceUrl, length, 0, 0});
        stream.insert(stream.end(), length / 4, 0x41414141);
    };
    for (unsigned i = 0; i < 59999; ++i) addUrl(172);
    const auto last = stream.size();
    addUrl(52);
    stream.insert(stream.end(), {kEndStream, 8});
    policy.maxCommands = 60000;
    check(stream.size() * 4 == kMaxGraphicStreamBytes && validateStream() == SF_OK);
    --policy.maxCommands;
    check(validateStream() == SF_FORMAT);
    ++policy.maxCommands;
    stream.resize(last);
    addUrl(56);
    stream.insert(stream.end(), {kEndStream, 8});
    check(validateStream() == SF_FORMAT);

    // UTF-8 Windows installation path in RURL (e.g. Chinese directory) must validate cleanly.
    {
        const char utf8Url[] = "D:\\Audio\\\xe5\xbc\xa0\xe4\xbc\x9f\\Plug-Ins V17\\ProQ4.bundle";
        const unsigned urlLen = static_cast<unsigned>(sizeof(utf8Url) - 1u);
        const unsigned padded = (urlLen + 3u) & ~3u;
        stream = header;
        stream.insert(stream.end(), {kDataHere, 28u + padded, kTypeChar, kPurposeResourceUrl, urlLen, 0, 0});
        const size_t payloadOff = stream.size();
        stream.insert(stream.end(), padded / 4u, 0u);
        std::memcpy(reinterpret_cast<char *>(stream.data() + payloadOff), utf8Url, urlLen);
        stream.insert(stream.end(), {kEndStream, 8});
        policy = ValidationPolicy{};
        check(validateStream() == SF_OK);
        // Invalid UTF-8 continuation byte must still be rejected.
        reinterpret_cast<unsigned char *>(stream.data() + payloadOff)[0] = 0xffu;
        check(validateStream() == SF_FORMAT);
    }

    // Dual-monitor DPI fallback (200% -> 100%) must not stay stuck at 2.0f when actualScale returns to 1.0f.
    {
        sfwp::gui::DpiNegotiationState dpi{};
        dpi.recordDpiChange(2.0f, 1.0f);
        dpi.setGuiScale(2.0f);
        check(dpi.effectiveHostScale() == 2.0f);
        dpi.setActualScale(2.0f);
        check(dpi.effectiveHostScale() == 2.0f);
        dpi.setActualScale(1.0f);
        check(dpi.effectiveHostScale() == 1.0f);
        sfwp::gui::DpiNegotiationState guiOnly{};
        guiOnly.recordDpiChange(2.0f, 1.0f);
        guiOnly.setGuiScale(1.0f);
        check(guiOnly.effectiveHostScale() == 1.0f);
    }
}

static void test_lanes_and_header() {
    using namespace sfwp::block;
    static_assert(int(Origin::linuxChild) == 2 && int(Origin::container) == 3);
    const Plan plan{48000, 8, 2, 0, 2, 0, 0};
    float data[18]{};
    SfChannel in[]{{data, 2, SF_FLOAT32, {}}, {data + 1, 2, SF_FLOAT32, {}}};
    SfChannel out[]{in[0], in[1]};
    Block b{};
    b.main = {in, 2};
    b.out = {out, 2};
    b.rate = plan.rate;
    b.frames = 8;
    check(validate(plan, b) == Result::ok); // interleaved, in place
    out[1].data = data + 3;
    check(validate(plan, b) == Result::overlap); // shifted by one frame
    out[1] = in[0];
    check(validate(plan, b) == Result::overlap); // duplicate output
    out[1] = in[1];
    in[0].stride = 0;
    check(validate(plan, b) == Result::invalid);
    in[0].stride = 2;
    alignas(SfChannel) unsigned char storage[2 * sizeof(SfChannel) + 1]{};
    auto *unaligned = reinterpret_cast<SfChannel *>(storage + 1);
    b.main.channels = unaligned;
    check(validate(plan, b) == Result::invalid);
    b.main.channels = in;
    b.out.channels = unaligned;
    check(validate(plan, b) == Result::invalid);
    b.out.channels = out;
    auto withCoef = plan;
    withCoef.coefficients = 1;
    b.coefficients = {reinterpret_cast<const float *>(storage + 1), 1};
    check(validate(withCoef, b) == Result::invalid);

    struct Canvas {
        std::string labels;
        void box(int, int, int, int, uint32_t) {}
        void drawText(float, float, float, float, const char *s, float, int, uint32_t) {
            labels += s;
            labels += '|';
        }
    };
    auto header = [](int width, int page, int count) {
        Canvas c;
        sfwp::gui::ControlRenderer<Canvas>{}.drawPanelBackdrop(c, width, 100, "Title", page, count);
        return c.labels;
    };
    check(header(179, 2, 3) == "Title|");
    check(header(180, 0, 3) == "Title|Prev|1|Next|");
    check(header(360, 123, 125) == "Title|Prev|123|Next|");
    check(header(480, 1, 1) == "Title|");
}

static void test_meters() {
    sfwp::meter::RemoteTelemetry remote;
    sfwp::meter::Values<2> levels{};
    remote.reset(7);
    WsgTelemetryFrame buf{};
    float peak[] = {0.25f, 1.0f};
    wsg_telemetry_write(&buf, 1, 7, WSG_TELEM_FLAG_PEAK, 2, peak, nullptr, 0, 0, 0, nullptr);
    check(remote.ingest(&buf, sizeof(buf)) == WSG_TELEM_OK);
    check(remote.ingest(&buf, sizeof(buf)) == WSG_TELEM_ERR_STALE_SEQ);
    check(remote.ingest(&buf, sizeof(buf) - 1) == WSG_TELEM_ERR_NULL);
    wsg_telemetry_write(&buf, 2, 8, 0, 2, nullptr, nullptr, 0, 0, 0, nullptr);
    check(remote.ingest(&buf, sizeof(buf)) == WSG_TELEM_ERR_EPOCH);
    buf.epoch = 7;
    buf.peak[1] = std::numeric_limits<float>::quiet_NaN();
    check(remote.ingest(&buf, sizeof(buf)) == WSG_TELEM_ERR_NONFINITE);
    ++buf.seq;
    check(remote.ingest(&buf, sizeof(buf)) == WSG_TELEM_ERR_TORN);
    remote.applyTo(levels, 2);
    check(remote.acceptedFrames == 1 && remote.rejectedFrames == 5);
    check(levels.peak[0] == 0.25f && levels.clip[1] == 1);
    remote.reset(8);
    check(!remote.active && !remote.latchedClipMask && !remote.lastSeq);
}

static void test_gestures() {
    using namespace sfwp::automation;
    struct Session { Gesture gesture; std::vector<int> calls; } session;
    Binding b{[](int op, int64_t ref, void *, void *, void *) {
        auto &s = *reinterpret_cast<Session *>(ref);
        s.calls.push_back(op);
        check(!s.gesture.reset()); // synchronous re-entry must not cancel the outer edit
        return 0;
    }, reinterpret_cast<int64_t>(&session), 1, 2};
    auto &g = session.gesture;
    check(g.begin(b) && !g.begin(b));
    check(g.value(b, 250) && !g.value(b, 250));
    check(!g.value(b, std::numeric_limits<double>::quiet_NaN()));
    Binding stale = b;
    ++stale.ref2;
    check(!g.end(stale) && g.active());
    check(g.end(b) && !g.active());
    check(session.calls == std::vector<int>({17, 16, 18}));
}

#ifdef SFWP_PROXY
// test_control.py generates the real ref_block registry and descriptor for this fixture.
#include "linux_rt/control/control_fixture.hpp"

static void test_control_payloads(Host &host) {
    const auto &api = host.slot.api();
    auto *h = &host.slot.h;
    const auto original = host.save();
    alignas(Image) unsigned char wire[sizeof(Image) + 1]{};
    SfBytes chunk{wire + 1, sizeof(Image) - 1, 0};
    check(api.save(h, &chunk) == SF_SIZE && chunk.length == sizeof(Image));
    check(api.restore(h, &chunk) == SF_SIZE);
    ++chunk.capacity;
    check(api.WP_GetChunk(h, sfwp::snapshotTag, &chunk, true) == SF_OK);
    check(!std::memcmp(chunk.data, &original, sizeof(Image)));
    check(api.WP_SetControllerValue(h, 0, 4000) == SF_OK && host.slot.reportedDelay() == 1024);
    const auto before = host.save();
    auto unchanged = [&] {
        const auto image = host.save();
        check(host.slot.reportedDelay() == 1024 && !std::memcmp(&image, &before, sizeof(image)));
    };
    check(api.restore(h, nullptr) == SF_SIZE);
    check(api.restore(h, reinterpret_cast<const SfBytes *>(wire + 1)) == SF_SIZE);
    check(api.WP_SetPluginValueBinary(h, "sf.state.v1", nullptr, sizeof(Image)) == SF_SIZE);
    for (size_t n = 0; n < sizeof(Image); ++n) {
        chunk.length = n;
        check(api.WP_SetChunk(h, sfwp::snapshotTag, &chunk) == SF_SIZE);
    }
    chunk.length = sizeof(Image);
    check(api.WP_SetChunk(h, 0x46555452, &chunk) == SFWP_UNSUPPORTED);
    check(api.WP_GetParamState(h, 0, reinterpret_cast<double *>(wire + 1)) == SF_INVALID);
    check(api.WP_UpdateAlgBuf(h, reinterpret_cast<SfParams *>(wire + 1)) == SF_INVALID);
    alignas(int32_t) unsigned char fit[sizeof(int32_t) * sfwp::N + 1]{};
    const int32_t invalid = INT32_MAX;
    std::memcpy(fit + sizeof(fit) - sizeof(invalid), &invalid, sizeof(invalid));
    check(sfwpLoadStates(h, fit + 1, SFWP_SETUP_A, sfwp::N) == SF_INVALID);
    unchanged();
    std::memset(fit, 0, sizeof(fit));
    check(sfwpLoadStates(h, fit + 1, SFWP_SETUP_B, sfwp::N) == SF_OK);
    check(host.save().values[1][0] == 20);
    check(api.restore(h, &chunk) == SF_OK);
    check(api.WP_SetControllerValue(h, 0, 4000) == SF_OK);
    unchanged();
    check(api.WP_SetControllerValue(h, -1, 0) == SF_INVALID);
    check(api.WP_SetControllerValue(h, sfwp::N, 0) == SF_INVALID);
    check(!sfwp::controls::validState(UINT32_MAX, 0));
    check(!sfwpValidEdit(sfwp::N, 1));
    const double inf = std::numeric_limits<double>::infinity();
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), inf, -inf}) {
        check(api.WP_SetControllerValue(h, 0, bad) == SF_INVALID);
        sfwp::controls::Change batch[] = {{0, 1000}, {1, bad}};
        check(sfwpCommitControls(h, batch, 2) == SF_INVALID);
        Image corrupt = original;
        corrupt.values[1][sfwp::N - 1] = bad;
        check(api.WP_SetPluginValueBinary(h, "sf.state.v1", &corrupt, sizeof(corrupt)) == SF_FORMAT);
    }
    char overlong[97];
    std::fill_n(overlong, sizeof(overlong), '1');
    int status = 0;
    check(api.WP_SetControllerValueFromText(h, 0, overlong, &status) == SF_INVALID && status == SF_INVALID);
    unchanged();

    // Reject malformed memory objects before requesting a borrowed pointer.
    struct Memory { const void *data; uint64_t length; mutable bool borrowed; } mem{wire + 1, sizeof(Image) - 1, false};
    host.slot.b.getLength = [](const void *obj) { return static_cast<const Memory *>(obj)->length; };
    host.slot.b.getBytes = [](const void *obj) {
        auto &m = *static_cast<const Memory *>(obj);
        m.borrowed = true;
        return m.data;
    };
    auto read = [&] { return host.slot.borrowBytes(&mem, chunk, sizeof(Image), sizeof(Image)); };
    check(read() == SF_SIZE && !mem.borrowed);
    ++mem.length;
    check(read() == SF_OK && mem.borrowed);
    check(api.WP_SetChunk(h, sfwp::snapshotTag, &chunk) == SF_OK);
    check(host.save().values[0][0] == 1000 && host.slot.reportedDelay() == 0);
    check(api.WP_SetControllerValueFromText(h, 0, "4000", &status) == SF_OK && status == SF_OK);
    unchanged();
}

void Host::liveLock() {
    auto image = save();
    set(0, 4000); set(1, 3); set(2, 1);
    check(sfwpLiveLocked(&slot.h));
    check(sfwpSetParamLock(&slot.h, 3, true) == SF_OK);
    check(sfwpConstrained(&slot.h, 3, 1.) == 0.);
    {
        Control panel(this);
        check(sfproxy::userEdit(panel, 0, 1000) == SF_OK);
        check(slot.reportedDelay() == 1024);
        sfwp::controls::Change preset[] = {{0, 1000}, {1, 1}, {3, 1}};
        check(sfproxy::userEdits(panel, preset, 3, false) == SF_OK);
        auto state = save();
        check(state.values[0][0] == 4000 && state.values[0][3] == 0);
#ifdef SINGLE_LOCK
        check(state.values[0][1] == 1);
#else
        check(state.values[0][1] == 3);
#endif
        sfwp::controls::Change batch[] = {{2, 0}, {0, 1000}};
        check(sfwpCommitControls(&slot.h, batch, 2) == SF_STATE);
    }
    // Host automation, real-world writes and FIT state packets bypass both panel policies.
    check(slot.api().WP_SetControllerValue(&slot.h, 0, 1000) == SF_OK);
    check(slot.reportedDelay() == 0 && save().values[0][0] == 1000);
    set(1, 2); set(3, 5);
    check(save().values[0][1] == 2 && save().values[0][3] == 5);
    Wp17Buffer* packetOut = nullptr;
    check(WP_UpdatePar(this, 0, 1000, &packetOut) == SF_OK && packetOut == &packet);
    check(staging.values[0] == 20000 && save().values[0][0] == 20000);
    check(callback(WP17_RELEASE, n.reference, packetOut, nullptr, nullptr) == SF_OK);
    set(2, 0); check(!sfwpLiveLocked(&slot.h));
    set(2, 1);

    // XPst decodes to the same two-bank snapshot. Only a momentary trigger is cleared.
    for (auto &bank : image.values) { bank[1] = 4; bank[3] = 4; bank[4] = 1; }
    image.values[0][0] = 5000;
    image.values[1][2] = 1;
    image.bank = 1;
    const auto epoch = n.activeTelemetryEpoch();
    recall(image);
    check(n.activeTelemetryEpoch() != epoch && delivered.values[0] == 1000 && delivered.values[3] == 4);
    auto result = save();
    check(result.bank == 1 && slot.reportedDelay() == 0 && sfwpLiveLocked(&slot.h));
    for (auto &bank : result.values) {
        check(bank[1] == 4 && bank[3] == 4);
#ifdef PROJECT_TRIGGER_INDEX
        check(bank[PROJECT_TRIGGER_INDEX] == 0 && delivered.values[PROJECT_TRIGGER_INDEX] == 0);
#else
        check(bank[4] == 1);
#endif
    }
    sfwp::controls::Change edits[] = {{0, 4000}, {3, 0}};
    check(sfwpCommitControls(&slot.h, edits, 2) == SF_OK);
    check(save().values[1][0] == 1000 && save().values[1][3] == 4);
    check(sfwpConstrained(&slot.h, 3, 1.) == 0.);
    check(slot.api().WP_SetActiveSetupType(&slot.h, SFWP_SETUP_A) == SF_OK);
    check(!sfwpLiveLocked(&slot.h) && slot.reportedDelay() == 1024 && save().values[0][0] == 5000);
    set(2, 1);
    int32_t states[sfwp::N]{};
    check(sfwpLoadStates(&slot.h, states, SFWP_SETUP_A, sfwp::N) == SF_OK);
    check(!sfwpLiveLocked(&slot.h) && slot.reportedDelay() == 0 && save().values[0][3] == -12);
    set(2, 1);
    char buf[8]; SfText out{buf, sizeof(buf), 0};
    check(slot.api().WP_TextCommandWithReply(&slot.h, "reset", &out) == SF_OK);
    check(!sfwpLiveLocked(&slot.h) && save().values[0][0] == 1000);
    check(sfwpSetParamLock(&slot.h, 3, false) == SF_OK && sfwpConstrained(&slot.h, 3, 1.) == 1.);
    Control panel(this);
    check(sfproxy::userEdit(panel, 0, 4000) == SF_OK && slot.reportedDelay() == 1024);
}
#endif

int main([[maybe_unused]] int argc, [[maybe_unused]] char **argv) {
#ifdef SFWP_PROXY
    if (argc == 2) {
        Host host;
        std::string_view name = argv[1];
        if (name == "lock") host.liveLock();
        else if (name == "payloads") test_control_payloads(host);
        else if (name == "reentry") host.reentry();
        else if (name == "telemetry") host.telemetry();
        else return 2;
        return 0;
    }
#endif
    test_serialization();
    test_lanes_and_header();
    test_meters();
    test_gestures();
    std::puts("PASS: test_control_quality");
}
