// Build like tests/test_control_quality.cpp with the ref_block fixture, C++20 and -pthread.
#include "control/control_fixture.hpp"
#include "proxy_commands.cpp"
#include "proxy_input.cpp"
#include <limits>
#include <semaphore>
#include <thread>

// Unknown struct selectors must never attempt to bind external memory.
FARPROC GetProcAddress(HMODULE, const char *) { std::abort(); }

namespace {
void checkContext(uint32_t epoch, uint32_t clip) {
    CHECK(sfwpCurrentBindingEpoch() == epoch && sfwpCurrentClipResetGen() == clip);
}

void counterWrap() {
    Host host;
    auto &n = host.n;
    n.telemetryEpoch = UINT32_MAX;
    n.bindingGeneration = UINT64_MAX;
    n.advanceBinding();
    CHECK(n.activeTelemetryEpoch() == 1 && n.bindingGeneration == 1);
    n.desiredCoefRev = n.deliveredCoefRev = UINT64_MAX;
    n.invalidateTelemetryLifecycle(true);
    CHECK(n.activeTelemetryEpoch() == 2 && n.coefsDirty);
    Control access(&host);
    sfproxy::flushDirtyCoefs(access);
    CHECK(host.submits == 1 && !n.coefsDirty && !n.deliveredCoefRev);
    n.deliveredCoefs(UINT64_MAX);
    CHECK(!n.coefsDirty && !n.deliveredCoefRev);
}

void bindingIsolation() {
    std::binary_semaphore entered{0}, left{0};
    std::thread second;
    {
        ScopedBindingEpoch first(11, 101);
        second = std::thread([&] {
            {
                ScopedBindingEpoch other(22, 202);
                entered.release();
                left.acquire();
                checkContext(22, 202);
            }
            checkContext(1, 0);
        });
        entered.acquire();
        checkContext(11, 101);
        {
            ScopedBindingEpoch nested(0, 0xff000003u);
            checkContext(1, 3);
        }
        checkContext(11, 101);
    }
    left.release();
    second.join();
    checkContext(1, 0);
}

// Pause after the host took the first candidate, with Slot::control unlocked.
struct GatedHost : Host {
    std::binary_semaphore submitted{0}, resume{0};

    GatedHost() {
        n.allocate = [](int op, int64_t ref, void *req, void *other, void *out) {
            auto &host = *reinterpret_cast<Host *>(ref);
            if (op == WP17_ALLOCATE) CHECK(host.submits == host.releases);
            int rc = Host::callback(op, ref, req, other, out);
            if (op == WP17_SUBMIT && host.submits == 1) {
                if (host.n.pending) {
                    CHECK(WP_ReadMetersReceive(&host) == SF_STATE && host.n.pending);
                }
                auto &gate = static_cast<GatedHost &>(host);
                gate.submitted.release();
                gate.resume.acquire();
            }
            return rc;
        };
    }
};

void lockDuringSubmit(bool failCorrection) {
    GatedHost host;
    host.n.primaryView = &host;
    std::thread writer([&] {
        host.submitted.acquire();
        CHECK(host.delivered.values[0] == 5000 && host.delivered.values[2] == 0);
        if (failCorrection) host.set(0, 2000); // Also supersede the target revision.
        host.set(2, 1);
        host.failSubmit = failCorrection;
        host.resume.release();
    });
    Control panel(&host);
    sfwp::controls::Change batch[] = {{0, 5000}, {3, 2}};
    const int rc = failCorrection ? sfproxy::userEdits(panel, batch, 2, false)
                                  : sfproxy::userEdit(panel, 0, 5000);
    writer.join();
    CHECK(rc == SF_STATE && panel.isTopLevel());
    CHECK(host.submits == 2 && host.releases == 2);
    const auto local = host.save();
    CHECK(local.values[0][0] == (failCorrection ? 2000 : 1000));
    CHECK(local.values[0][3] == 0 && host.slot.reportedDelay() == 0);
    if (failCorrection) {
        CHECK(host.n.coefsDirty && host.delivered.values[0] == 5000);
        host.failSubmit = false;
        sfproxy::flushDirtyCoefs(panel);
        CHECK(host.submits == 3 && host.releases == 3);
    }
    CHECK(host.delivered.values[0] == local.values[0][0]);
    CHECK(host.delivered.values[2] == 1 && host.delivered.values[3] == 0);
    CHECK(!host.n.coefsDirty && host.n.deliveredCoefRev == host.n.desiredCoefRev);
}

void setupMeters(Host &host) {
    host.n.telemetrySegmentCount = 2;
    host.n.telemetrySegments[0] = {WP17_MEM_STATES, 0, 24, 50};
    host.n.telemetrySegments[1] = {WP17_MEM_STATES, 0, 74, 16};
}

void malformedHostRequests() {
    Host host;
    const auto revision = host.n.desiredCoefRev;
    constexpr auto future = 0xffffffffu;
    CHECK(WP_SetPluginInfo_int32_t(&host, future, -1, INT64_MAX) == SFWP_UNSUPPORTED);
    CHECK(WP_SetPluginInfo_double(&host, future, 0., -1) == SFWP_UNSUPPORTED);
    CHECK(WP_SetPluginInfo_struct(&host, future, nullptr, 0) == SFWP_UNSUPPORTED);
    for (int64_t index : {int64_t(-1), int64_t(sfwp::N), INT64_MAX}) {
        CHECK(WP_SetPluginInfo_double(&host, SF_PROXY_REAL, 500., index) == SF_INVALID);
    }
    for (double value : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        CHECK(WP_SetPluginInfo_double(&host, SF_PROXY_REAL, value, 0) == SF_INVALID);
    }
    alignas(Wp17Buffer *) unsigned char data[sizeof(Wp17Location) + 1]{};
    auto **out = reinterpret_cast<Wp17Buffer **>(data + 1);
    CHECK(WP_UpdateAlgBuf(&host, out) == SF_INVALID);
    CHECK(WP_ReadMetersSend(&host, out) == SF_INVALID && !host.n.pending);
    Wp17Location location{};
    location.stateOffset = -1;
    std::memcpy(data + 1, &location, sizeof(location));
    CHECK(WP_LocateDSP(&host, data + 1, nullptr, nullptr) == SF_INVALID);
    location.stateOffset = 17;
    location.coefficientOffset = INT32_MAX;
    std::memcpy(data + 1, &location, sizeof(location));
    CHECK(WP_LocateDSP(&host, data + 1, nullptr, nullptr) == SF_INVALID);
    CHECK(!host.n.historyOffset && !host.n.offset);
    location.coefficientOffset = 21;
    std::memcpy(data + 1, &location, sizeof(location));
    CHECK(WP_LocateDSP(&host, data + 1, nullptr, nullptr) == SF_OK);
    CHECK(host.n.historyOffset == 17 && host.n.offset == 21);
    Wp17Buffer *packet = &host.packet;
    CHECK(WP_UpdatePar(&host, UINT32_MAX, 1, &packet) == SF_INVALID && !packet);
    CHECK(WP_TextCommandWithReply(&host, "reset", nullptr) == SF_INVALID);
    CHECK(host.n.desiredCoefRev == revision && !host.submits && !host.releases);

    SfProxyTransport t{sizeof(t) - 1, 1, 0, 0};
    std::memcpy(data + 1, &t, sizeof(t));
    CHECK(WP_SetPluginInfo_struct(&host, SF_PROXY_TRANSPORT, data + 1, 0) == SF_SIZE);
    t.size = sizeof(t);
    std::memcpy(data + 1, &t, sizeof(t));
    CHECK(WP_SetPluginInfo_struct(&host, SF_PROXY_TRANSPORT, data + 1, 0) == SF_OK);
    CHECK(!sfinput::isControlBusy(host.n, INT32_MAX));
    SfDrawList draw{};
    draw.count = 1;
    draw.items[0].rect = {0, 0, 100, 100};
    draw.items[0].vertical = INT32_MAX;
    sfinput::HitResult hit{};
    CHECK(sfinput::hitDrawList(draw, 10, 10, sfwp::N, true, hit) == SF_FORMAT && hit.index == -1);
}

void packedHostObjects() {
    Host host;
    struct FixedString { char *bytes; uint64_t capacity; };
    char text[5] = "keep";
    FixedString fixed{text, 3};
    host.slot.b.assignText = [](void *out, const char *src) {
        FixedString dst;
        std::memcpy(&dst, out, sizeof(dst));
        CHECK(std::strlen(src) <= dst.capacity);
        std::memcpy(dst.bytes, src, std::strlen(src) + 1);
        return out;
    };
    CHECK(host.slot.assignFixedText(&fixed, "test") == SF_SIZE && !std::strcmp(text, "keep"));
    fixed.capacity = 4;
    CHECK(host.slot.assignFixedText(&fixed, "test") == SF_OK && !std::strcmp(text, "test"));
    host.slot.b.getLength = [](const void *obj) {
        uint64_t size;
        std::memcpy(&size, static_cast<const char *>(obj) + sizeof(char *), sizeof(size));
        return size;
    };
    host.slot.b.getBytes = [](const void *obj) -> const void * {
        char *p;
        std::memcpy(&p, obj, sizeof(p));
        return p;
    };
    SfBytes span{};
    alignas(8) unsigned char storage[sizeof(fixed) + 8]{};
    for (int offset = 1; offset < 8; ++offset) {
        auto *obj = storage + offset;
        std::memcpy(obj, &fixed, sizeof(fixed));
        std::memcpy(text, "keep", 5);
        CHECK(host.slot.assignFixedText(obj, "hello") == SF_SIZE && !std::strcmp(text, "keep"));
        CHECK(host.slot.assignFixedText(obj, "okay") == SF_OK && !std::strcmp(text, "okay"));
        CHECK(host.slot.borrowBytes(obj, span, 4, 4, 2) == SF_OK && span.data == text && span.length == 4);
    }
    auto *wrap = reinterpret_cast<char *>(UINTPTR_MAX - 2);
    CHECK(host.slot.borrowBytes(wrap, span, 0, 8) == SF_INVALID);
    CHECK(host.slot.assignFixedText(wrap, "test") == SF_INVALID);
    fixed.bytes = wrap;
    CHECK(host.slot.borrowBytes(&fixed, span, 4, 4) == SF_INVALID);
    CHECK(host.slot.assignFixedText(&fixed, "test") == SF_INVALID);
}

void packetBounds() {
    Host host;
    host.n.allocate = [](int op, int64_t ref, void *request, void *, void *result) -> int {
        auto &h = *reinterpret_cast<Host *>(ref);
        auto *bad = reinterpret_cast<char *>(&h.packet) + 1;
        if (op == WP17_ALLOCATE) *static_cast<Wp17Buffer **>(result) = reinterpret_cast<Wp17Buffer *>(bad);
        else {
            CHECK(op == WP17_RELEASE && request == bad);
            ++h.releases;
        }
        return SF_OK;
    };
    Wp17Buffer *packet = nullptr;
    CHECK(WP_UpdateAlgBuf(&host, &packet) == SF_SIZE && !packet && host.releases == 1);
    host.n.allocate = [](int op, int64_t ref, void *request, void *other, void *result) {
        const int rc = Host::callback(op, ref, request, other, result);
        if (op == WP17_ALLOCATE) --(*static_cast<Wp17Buffer **>(result))->words;
        return rc;
    };
    CHECK(WP_UpdatePar(&host, 0, 500, &packet) == SF_SIZE && !packet);
    CHECK(host.releases == 2 && !host.submits && host.save().values[0][0] == 1000.);
    setupMeters(host);
    CHECK(WP_ReadMetersSend(&host, &packet) == SFWP_UNSUPPORTED && !packet);
    CHECK(!host.n.pending && !host.liveMeters);
}

void sendFrame(Host &host, uint32_t seq) {
    Wp17Buffer *head = nullptr;
    CHECK(WP_ReadMetersSend(&host, &head) == SF_OK && head == host.segments);
    CHECK(head->next == host.segments + 1 && host.liveMeters == 2);
    const float peak[] = {.25f, .5f}, rms[] = {.125f, .25f};
    wsg_telemetry_write(head->data, seq, host.n.activeTelemetryEpoch(),
                        WSG_TELEM_FLAG_PEAK | WSG_TELEM_FLAG_RMS | WSG_TELEM_FLAG_GR | WSG_TELEM_FLAG_CLIP,
                        2, peak, rms, 2, -3.f, 0, nullptr);
    auto &compute = host.compute;
    compute.magic = WSG_COMPUTE_MAGIC;
    compute.version = 1;
    compute.seq = compute.seq_commit = host.meter.seq;
    compute.epoch = host.meter.epoch;
    compute.topology = 3;
    compute.active_backend = 2;
}

void invalidReadback() {
    Host host;
    setupMeters(host);
    sendFrame(host, 1);
    CHECK(WP_ReadMetersReceive(&host) == SF_OK);
    auto &segment = host.segments[1];
    for (int i = 0; i < 4; ++i) {
        sendFrame(host, 2);
        CHECK(segment.data == &host.compute && segment.words == WSG_COMPUTE_WORDS && segment.offset == 74);
        if (i == 0) segment.data = nullptr;
        if (i == 1) segment.data = reinterpret_cast<void *>(UINTPTR_MAX - 1);
        if (i == 2) --segment.words;
        if (i == 3) ++segment.offset;
        CHECK(WP_ReadMetersReceive(&host) == SF_OK && host.n.segmentsDesynced);
        CHECK(host.n.remoteTelemetry.acceptedFrames == 1 && host.n.rawTelemetryUpdates == 2);
        // Leave the damaged packet in place. Send must retire it before reuse.
    }
    sendFrame(host, 2);
    CHECK(WP_ReadMetersReceive(&host) == SF_OK && host.n.remoteTelemetry.acceptedFrames == 2);
}

void packedReadback() {
    alignas(8) unsigned char meters[sizeof(WsgTelemetryFrame) + 1], compute[sizeof(WsgComputeTelemetryV1) + 3];
    Host host;
    setupMeters(host);
    for (bool torn : {true, false}) {
        sendFrame(host, 1);
        if (torn) ++host.compute.seq_commit;
        std::memcpy(meters + 1, &host.meter, sizeof(host.meter));
        std::memcpy(compute + 3, &host.compute, sizeof(host.compute));
        host.segments[0].data = meters + 1;
        host.segments[1].data = compute + 3;
        CHECK(WP_ReadMetersReceive(&host) == SF_OK && host.n.segmentsDesynced == torn);
        CHECK(host.n.remoteTelemetry.acceptedFrames == (torn ? 0u : 1u));
        CHECK(host.n.rawTelemetryUpdates == (torn ? 0u : 2u));
        host.segments[0].data = &host.meter;
        host.segments[1].data = &host.compute;
    }
    CHECK(host.n.meters.peak[1] == .5f && host.n.segmentLastSeq[1] == 2);
}

void checkEmpty(const sfbridge::Native &n) {
    CHECK(!n.held && !n.remoteMetersActive() && !n.meters.peak[1] && !n.meters.clip[1]);
    CHECK(!n.remoteTelemetry.frame.rms[1] && !n.remoteTelemetry.frame.gr_db);
    CHECK(!n.spectrumActive && !n.spectrumHeader.gr_db && n.spectrumBandGr.empty());
    CHECK(!n.segmentActive[0] && !n.segmentActive[1]);
    CHECK(n.rawTelemetry[0].empty() && n.rawTelemetry[1].empty());
}

void resetInFlight() {
    Host host;
    setupMeters(host);
    auto &n = host.n;
    sendFrame(host, 1);
    const auto request = n.meterPendingConfigGen;
    std::thread reset([&] {
        CHECK(WP_ResetAudioBuffers(&host) == SF_OK);
        CHECK(WP_ResetAudioBuffers(&host) == SF_OK);
        Wp17Buffer *head = host.segments;
        CHECK(WP_ReadMetersSend(&host, &head) == SF_STATE && !head);
    });
    reset.join();
    CHECK(n.pending && n.meterPendingConfigGen == request && n.telemetryConfigGeneration != request);
    CHECK(host.liveMeters == 2 && n.meterBuf == host.segments);
    CHECK(WP_ReadMetersReceive(&host) == SF_STATE && !n.pending);
    CHECK(WP_ReadMetersReceive(&host) == SF_STATE && n.rawTelemetryUpdates == 0);
    checkEmpty(n);
    sendFrame(host, 1);
    CHECK(WP_ReadMetersReceive(&host) == SF_OK && n.remoteTelemetry.acceptedFrames == 1);
    CHECK(n.meters.peak[1] == .5f && n.rawTelemetryUpdates == 2);
    CHECK(WP_ResetAudioBuffers(&host) == SF_OK);
    checkEmpty(n);
}

void switchWhilePending() {
    GatedHost host;
    setupMeters(host);
    auto &n = host.n;
    sendFrame(host, 1);
    CHECK(WP_ReadMetersReceive(&host) == SF_OK && n.held && n.meters.peak[1] == .5f);
    CHECK(n.meters.clip[1] && n.remoteTelemetry.frame.rms[1] == .25f && n.remoteTelemetry.frame.gr_db == -3);
    n.spectrumActive = true;
    n.spectrumHeader.gr_db = -6.f;
    n.spectrumBandGr = {-6.f};
    sendFrame(host, 2);
    const auto epoch = n.activeTelemetryEpoch();
    std::thread completion([&] {
        host.submitted.acquire();
        {
            Control read(&host);
            CHECK(n.activeTelemetryEpoch() != epoch && n.pending);
            checkEmpty(n); // Already clear inside the A/B callback, before idle or Receive.
        }
        CHECK(WP_ReadMetersReceive(&host) == SF_STATE && !n.pending);
        host.resume.release();
    });
    {
        Control panel(&host);
        CHECK(sfproxy::switchSetup(panel, SFWP_SETUP_B) == SF_OK);
    }
    completion.join();
    checkEmpty(n);
    sendFrame(host, 1);
    CHECK(WP_ReadMetersReceive(&host) == SF_OK && n.meters.peak[1] == .5f);
}

void offlinePanelEditsAndReconnect() {
    Host host;
    host.n.primaryView = &host;
    // 1. Offline server: WP17_ALLOCATE fails (-1). UI edits must still commit locally
    //    (matching factory Waves offline editing) and stay dirty for reconnect.
    auto origAlloc = host.n.allocate;
    host.n.allocate = [](int op, int64_t, void *, void *, void *) -> int {
        return op == WP17_ALLOCATE ? -1 : SF_OK;
    };
    {
        Control panel(&host);
        sfwp::controls::Change batch[] = {{0, 3200}, {3, 2}};
        CHECK(sfproxy::userEdits(panel, batch, 2, false) == SF_OK);
        CHECK(host.n.coefsDirty && host.submits == 0 && host.releases == 0);
        const auto local = host.save();
        CHECK(local.values[0][0] == 3200 && local.values[0][3] == 2);
        CHECK(host.slot.reportedDelay() == 1024);
    }
    // 2. Server errors during WP17_SUBMIT: packet must be released cleanly, edit commits
    //    locally, and coefsDirty stays true until the server recovers.
    host.n.allocate = origAlloc;
    host.failSubmit = true;
    {
        Control panel(&host);
        CHECK(sfproxy::userEdit(panel, 0, 4800) == SF_OK);
        CHECK(host.n.coefsDirty && host.submits == 1 && host.releases == 1);
        CHECK(host.save().values[0][0] == 4800);
    }
    // 3. Server reconnects: flushDirtyCoefs pushes the committed offline edits and clears dirty.
    host.failSubmit = false;
    {
        Control idle(&host);
        sfproxy::flushDirtyCoefs(idle);
        CHECK(!host.n.coefsDirty && host.submits == 2 && host.releases == 2);
        CHECK(host.delivered.values[0] == 4800 && host.delivered.values[3] == 2);
    }
}

void offlineFlushBackoffAndRelocate() {
    Host host;
    int allocAttempts = 0;
    host.n.allocate = [](int op, int64_t ref, void *, void *, void *) -> int {
        auto &cnt = *reinterpret_cast<int *>(ref);
        if (op == WP17_ALLOCATE) {
            ++cnt;
            return SF_STATE;
        }
        return SF_OK;
    };
    host.n.reference = reinterpret_cast<int64_t>(&allocAttempts);
    host.set(0, 2500.);
    CHECK(host.n.coefsDirty);
    {
        Control guard(&host);
        // First background retry probes once and arms the 250ms offline backoff.
        sfproxy::flushDirtyCoefs(guard);
        CHECK(allocAttempts == 1 && host.n.coefsDirty && host.n.inCoefBackoff());
        // 50 rapid idle/UI polls within 250ms must not hit WP17_ALLOCATE again.
        for (int i = 0; i < 50; ++i) sfproxy::flushDirtyCoefs(guard);
        CHECK(allocAttempts == 1);
        // Advancing virtual clock by 250ms allows exactly one probe, then re-arms backoff.
        sfbridge::coefBackoffClockBiasMs().fetch_add(250u, std::memory_order_relaxed);
        sfproxy::flushDirtyCoefs(guard);
        CHECK(allocAttempts == 2 && host.n.inCoefBackoff());
    }
    // Restore live server and relocate DSP offset: backoff clears immediately (0ms wait)
    // and WP_UpdateAlgBuf at offset 0 followed by LocateDSP at offset 64 stays dirty until pushed to 64.
    host.n.reference = reinterpret_cast<int64_t>(&host);
    host.n.allocate = Host::callback;
    Wp17Location loc{};
    loc.coefficientOffset = 16;
    loc.stateOffset = 0;
    CHECK(WP_LocateDSP(&host, &loc, nullptr, nullptr) == SF_OK);
    CHECK(!host.n.inCoefBackoff() && host.n.coefsDirty);
    Wp17Buffer *pulled = nullptr;
    CHECK(WP_UpdateAlgBuf(&host, &pulled) == SF_OK && pulled && pulled->offset == 16);
    CHECK(!host.n.coefsDirty && host.n.deliveredCoefOffset == 16);
    CHECK(Host::callback(WP17_RELEASE, host.n.reference, pulled, nullptr, nullptr) == SF_OK);
    loc.coefficientOffset = 64;
    CHECK(WP_LocateDSP(&host, &loc, nullptr, nullptr) == SF_OK);
    CHECK(host.n.coefsDirty && host.n.offset == 64);
    {
        Control guard(&host);
        sfproxy::flushDirtyCoefs(guard);
        CHECK(!host.n.coefsDirty && host.n.deliveredCoefOffset == 64 && host.submits == 1);
        CHECK(host.delivered.values[0] == 2500.f);
    }
    // Also verify non-telemetry recall pushes immediately at top level without waiting for idle.
    host.n.telemetryDeclared = false;
    auto snap = host.save();
    snap.values[0][0] = 3600.;
    host.recall(snap);
    CHECK(!host.n.coefsDirty && host.submits == 2 && host.delivered.values[0] == 3600.f);
}

void blockEpochAndIndependentSpectrumAndRawTelemetry() {
    // 1. Block-effect WSGT + WSGC must keep accepting DSP epoch==1 after A/B switches bump activeTelemetryEpoch >= 2.
    {
        Host host;
        setupMeters(host);
        {
            Control guard(&host);
            CHECK(sfproxy::switchSetup(guard, SFWP_SETUP_B) == SF_OK);
            CHECK(sfproxy::switchSetup(guard, SFWP_SETUP_A) == SF_OK);
        }
        CHECK(host.n.activeTelemetryEpoch() >= 3u);
        Wp17Buffer *head = nullptr;
        CHECK(WP_ReadMetersSend(&host, &head) == SF_OK && head == host.segments);
        const float peak[] = {0.5f, 0.75f};
        wsg_telemetry_write(head->data, 1, 1u, WSG_TELEM_FLAG_PEAK, 2, peak, nullptr, 0, 0, 0, nullptr);
        host.compute = {};
        host.compute.magic = WSG_COMPUTE_MAGIC;
        host.compute.version = 1;
        host.compute.seq = host.compute.seq_commit = host.meter.seq;
        host.compute.epoch = 1u;
        host.compute.topology = 3;
        host.compute.active_backend = 2;
        CHECK(WP_ReadMetersReceive(&host) == SF_OK && !host.n.segmentsDesynced);
        CHECK(host.n.remoteTelemetry.acceptedFrames == 1 && host.n.meters.peak[1] == 0.75f);
    }
    // 2. WSGT + WSG2 independent monotonic sequence numbers (96/192 kHz cross-block & slow FFT hop)
    //    plus WP17_CHAIN unlink verification before WP17_RELEASE.
    {
        Host host;
        alignas(4) unsigned char specStorage[256]{};
        Wp17Buffer wrapperHead{};
        bool sawLinkedOnRelease = false;
        int wrapperReleases = 0;
        struct CustomCtx {
            Host *h;
            unsigned char *specMem;
            Wp17Buffer *wrapper;
            bool *linkedErr;
            int *wrapRel;
        } ctx{&host, specStorage, &wrapperHead, &sawLinkedOnRelease, &wrapperReleases};
        host.n.telemetrySegmentCount = 2;
        host.n.telemetrySegments[0] = {WP17_MEM_STATES, 0, 0, 50};
        host.n.telemetrySegments[1] = {WP17_MEM_STATES, 0, 50, 32};
        host.n.stateWords = 90;
        host.n.reference = reinterpret_cast<int64_t>(&ctx);
        host.n.allocate = [](int op, int64_t ref, void *req, void *other, void *out) -> int {
            auto &c = *reinterpret_cast<CustomCtx *>(ref);
            auto &h = *c.h;
            if (op == 36) return SF_OK;
            auto *p = static_cast<Wp17Buffer *>(req);
            auto **res = static_cast<Wp17Buffer **>(out);
            if (op == WP17_ALLOCATE) {
                if (p->memType == WP17_MEM_COEFS) {
                    h.packet = *p; h.packet.data = &h.staging; *res = &h.packet;
                    return SF_OK;
                }
                auto &seg = h.segments[h.liveMeters++];
                seg = *p;
                seg.data = (p->words == 50) ? static_cast<void *>(&h.meter) : static_cast<void *>(c.specMem);
                *res = &seg;
                return SF_OK;
            }
            if (op == WP17_CHAIN) {
                auto *b = static_cast<Wp17Buffer *>(other);
                p->next = b;
                *c.wrapper = *p;
                c.wrapper->next = p;
                *res = c.wrapper;
                return SF_OK;
            }
            if (op == WP17_SUBMIT) { ++h.submits; h.delivered = h.staging; return SF_OK; }
            if (op == WP17_RELEASE) {
                if (p->next != nullptr) *c.linkedErr = true;
                if (p == c.wrapper) { ++(*c.wrapRel); return SF_OK; }
                if (p == &h.packet) { ++h.releases; return SF_OK; }
                --h.liveMeters;
                return SF_OK;
            }
            return SF_INVALID;
        };
        Wp17Buffer *head = nullptr;
        CHECK(WP_ReadMetersSend(&host, &head) == SF_OK && head == &wrapperHead && host.liveMeters == 2);
        const float peak1[] = {0.2f, 0.4f};
        const float rtaBins[4] = {-40.f, -30.f, -20.f, -10.f};
        wsg_telemetry_write(&host.meter, 10, 1u, WSG_TELEM_FLAG_PEAK, 2, peak1, nullptr, 0, 0, 0, nullptr);
        CHECK(wsg_spectrum_write(specStorage, sizeof(specStorage), 3, 1u, WSG_TELEM_FLAG_RTA,
                                 WSG_SPECTRUM_FMT_F32, 2, peak1, nullptr, 0, 0.f,
                                 4, rtaBins, 0, nullptr, 0, nullptr) > 0u);
        CHECK(WP_ReadMetersReceive(&host) == SF_OK && !host.n.segmentsDesynced);
        CHECK(host.n.remoteTelemetry.acceptedFrames == 1 && host.n.spectrumAcceptedFrames == 1);
        // Next poll: WSGT advances to logical seq 11, while WSG2 stays at logical seq 3 (slow FFT hop).
        CHECK(WP_ReadMetersSend(&host, &head) == SF_OK);
        const float peak2[] = {0.6f, 0.8f};
        wsg_telemetry_write(&host.meter, 11, 1u, WSG_TELEM_FLAG_PEAK, 2, peak2, nullptr, 0, 0, 0, nullptr);
        CHECK(WP_ReadMetersReceive(&host) == SF_OK && !host.n.segmentsDesynced);
        CHECK(host.n.remoteTelemetry.acceptedFrames == 2 && host.n.meters.peak[1] == 0.8f);
        CHECK(host.n.spectrumAcceptedFrames == 1 && host.n.spectrumRta.size() == 4u);
        // Relocate forces releaseStaleMeterBuffer: verify all next pointers were unlinked and wrapperHead released.
        CHECK(WP_SetPluginInfo_int32_t(&host, code("sofs"), 4, 0) == SF_OK);
        {
            Control guard(&host);
            sfproxy::releaseStaleMeterBuffer(guard);
        }
        CHECK(!sawLinkedOnRelease && wrapperReleases == 1 && host.liveMeters == 0);
        host.n.reference = reinterpret_cast<int64_t>(&host);
        host.n.allocate = Host::callback;
    }
    // 3. Single-segment 16-word custom raw telemetry reaches saveRaw without being hijacked by WSGC/WSGT.
    {
        Host host;
        uint32_t customPayload[16]{};
        for (uint32_t i = 0; i < 16; ++i) customPayload[i] = 0x1000u + i;
        host.n.telemetrySegmentCount = 1;
        host.n.telemetrySegments[0] = {WP17_MEM_STATES, 0, 0, 16};
        host.n.allocate = [](int op, int64_t ref, void *req, void *other, void *out) -> int {
            auto &h = *reinterpret_cast<Host *>(ref);
            int rc = Host::callback(op, ref, req, other, out);
            if (op == WP17_ALLOCATE && static_cast<Wp17Buffer *>(req)->memType == WP17_MEM_STATES) {
                (*static_cast<Wp17Buffer **>(out))->data = h.segments[0].data;
            }
            return rc;
        };
        // Pre-bind custom payload through segments[0] after Send allocates it.
        host.n.allocate = Host::callback;
        Wp17Buffer *head = nullptr;
        CHECK(WP_ReadMetersSend(&host, &head) == SF_OK && head == host.segments);
        std::memcpy(&host.compute, customPayload, sizeof(customPayload));
        CHECK(WP_ReadMetersReceive(&host) == SF_OK && !host.n.segmentsDesynced);
        CHECK(host.n.rawTelemetryUpdates == 1u && host.n.rawTelemetry[0].size() == sizeof(customPayload));
        CHECK(std::memcmp(host.n.rawTelemetry[0].data(), customPayload, sizeof(customPayload)) == 0);
    }
}

void deleteBarrierRejectsReentry() {
    Slot &s = *sfproxy::cellAt(1);
    s.native = std::make_unique<sfbridge::Native>();
    auto &n = *s.native;
    void *key = &s;
    s.key.store(key);
    s.b.api = sfwpInternalTable(SFWP_VERSION, sizeof(SfApi));
    s.b.outputs = 2;
    s.gestures = std::make_unique<sfwp::automation::Gesture[]>(sfwp::N);
    CHECK(s.api().WP_CreateInstance(&s.h) == SF_OK);
    CHECK(sfwpBindTemplate(&s.h, code(sfwp::desc.mono), 2, 96000) == SF_OK);
    CHECK(s.api().WP_InitInstanceData(&s.h) == SF_OK);
    n.primaryView = key;
    CHECK(s.api().WP_SetAutomationRefCons(&s.h, 0, 1, 2) == SF_OK);
    bool releaseCallbackRan = false;
    struct DelCtx { void *k; bool *ran; } dctx{key, &releaseCallbackRan};
    n.reference = reinterpret_cast<int64_t>(&dctx);
    n.allocate = [](int op, int64_t ref, void *, void *, void *) -> int {
        auto &c = *reinterpret_cast<DelCtx *>(ref);
        if (op == 18) { // notifyRelease unlocked inside WP_DeleteInstance -> endGestures
            *c.ran = true;
            Wp17Buffer *dst = nullptr;
            CHECK(WP_SetPluginInfo_double(c.k, SF_PROXY_REAL, 500., 0) == SF_STATE);
            CHECK(WP_ReadMetersSend(c.k, &dst) == SF_STATE);
            CHECK(WP_DeleteInstance(c.k) == SF_STATE);
        }
        return SF_OK;
    };
    {
        Control g(key);
        sfproxy::notify(g, 0, sfproxy::Notice::begin);
    }
    CHECK(s.gestures[0].active());
    CHECK(WP_DeleteInstance(key) == SF_OK);
    CHECK(releaseCallbackRan && !s.key.load() && !s.native && !s.deleting);
}
} // namespace

int main() {
    bindingIsolation();
    counterWrap();
    malformedHostRequests();
    packedHostObjects();
    packetBounds();
    invalidReadback();
    packedReadback();
    resetInFlight();
    lockDuringSubmit(false);
    lockDuringSubmit(true);
    switchWhilePending();
    offlinePanelEditsAndReconnect();
    offlineFlushBackoffAndRelocate();
    blockEpochAndIndependentSpectrumAndRawTelemetry();
    deleteBarrierRejectsReentry();
    std::puts("PASS: test_control_edge");
}
