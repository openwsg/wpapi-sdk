/* C11 public-header regressions. Link with -pthread -lm. */
#include "native/wsg_async.h"
#include "native/wsg_latency.h"
#include "native/wsg_stepper.h"
#include "native/wsg_buffer_checks.h"
#include "native/wsg_compute_telemetry.h"
#include "native/wsg_spectrum_wsg2.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); abort(); \
} } while (0)

static void test_unaligned_samples(void) {
    _Alignas(4) unsigned char raw[1 + 3 * sizeof(float) + 1] = {0};
    WsgAudioBuffer lane = {raw + 1, 2, WSG_FLOAT32, {0, 0}};
    float f;
    int16_t pcm;
    CHECK(!wsg_lane_valid(&lane, 2));
    wsg_store_sample(&lane, 1, -.25f);
    memcpy(&f, raw + 1 + 2 * sizeof(f), sizeof(f));
    CHECK(f == -.25f && wsg_load_sample(&lane, 1) == f);
    wsg_store_sample(&lane, 0, NAN);
    CHECK(wsg_load_sample(&lane, 0) == 0.f);

    lane.format = WSG_PCM16;
    CHECK(!wsg_lane_valid(&lane, 2));
    wsg_store_sample(&lane, 1, -2.f);
    memcpy(&pcm, raw + 1 + 2 * sizeof(pcm), sizeof(pcm));
    CHECK(pcm == INT16_MIN && wsg_load_sample(&lane, 1) == -1.f);
    wsg_store_sample(&lane, 0, .5f);
    CHECK(wsg_load_sample(&lane, 0) == .5f);
    CHECK(raw[0] == 0 && raw[sizeof(raw) - 1] == 0);

    /* Unknown format must never write int16_t into a float buffer. */
    memset(raw, 0x5a, sizeof(raw));
    lane.format = 99;
    wsg_store_sample(&lane, 0, 0.75f);
    CHECK(wsg_load_sample(&lane, 0) == 0.f && raw[1] == 0x5a && raw[2] == 0x5a);
}

static void test_c11_stepper_and_latency(void) {
    WsgWindowStepper st = {999u};
    wsg_stepper_init(&st);
    CHECK(st.phase == 0u);
    CHECK(wsg_stepper_tick(&st, 4u) == 0u && wsg_stepper_tick(&st, 4u) == 1u);
    st.phase = 9u;
    CHECK(wsg_stepper_tick(&st, 4u) == 1u && st.phase == 2u);

    CHECK(wsg_round_delay_samples(-1.7) == 0);
    CHECK(wsg_round_delay_samples((double)NAN) == 0);
    CHECK(wsg_round_delay_samples((double)INFINITY) == INT32_MAX);
    CHECK(wsg_round_delay_samples(3.0e9) == INT32_MAX);
}

static void test_async_recovery_and_revoked_reclaim(void) {
    SfResourceLifetime life;
    SfAsyncQueue q;
    SfAsyncTicket t1, t2, t3;
    uint64_t seq = 0u;
    sf_life_init(&life, 1u, 0u, 0u, 0u);
    CHECK(sf_life_prepare(&life) && sf_life_activate(&life));
    CHECK(sf_async_init(&q, SF_DATA_STATEFUL, 2u, 0u, 0.0, 0.0));

    /* Stateful genesis -> gap fault -> bump history -> genesis recovery. */
    CHECK(sf_async_submit_ticket(&q, &life, sf_life_make_id(&life, 1u, 0u, 0u, 8u, 16u), &t1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_deliver_ticket(&q, &life, t1, life.history_gen, 0.5, 1.0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2u, 8u, &seq) == SF_ASYNC_ACCEPTED && q.healthy == 1u);

    CHECK(sf_async_submit_ticket(&q, &life, sf_life_make_id(&life, 2u, 1u, 16u, 8u, 32u), &t2) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_deliver_ticket(&q, &life, t2, life.history_gen, 0.5, 2.0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2u, 24u, &seq) == SF_ASYNC_GAP_FAULT && q.healthy == 0u);

    sf_life_bump_history(&life);
    sf_async_revoke_all(&q);
    CHECK(sf_async_submit_ticket(&q, &life, sf_life_make_id(&life, 1u, 0u, 24u, 8u, 40u), &t3) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_deliver_ticket(&q, &life, t3, life.history_gen, 0.75, 3.0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2u, 32u, &seq) == SF_ASYNC_ACCEPTED);
    CHECK(q.healthy == 1u && seq == 1u && q.live_history == 3.0);

    /* Revoked slots from overwritten latest-only transport must be reclaimable. */
    CHECK(sf_async_submit_ticket(&q, &life, sf_life_make_id(&life, 2u, 1u, 32u, 8u, 48u), &t1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_submit_ticket(&q, &life, sf_life_make_id(&life, 3u, 2u, 40u, 8u, 56u), &t2) == SF_ASYNC_ACCEPTED);
    sf_life_bump_history(&life);
    sf_async_revoke_all(&q);
    CHECK(sf_async_submit_ticket(&q, &life, sf_life_make_id(&life, 1u, 0u, 0u, 8u, 16u), &t3) == SF_ASYNC_ACCEPTED);
    /* Stale worker delivering t1 after slot reclaim must be rejected without touching t3. */
    CHECK(sf_async_deliver_ticket(&q, &life, t1, 1u, 0.1, 0.1, 1) == SF_ASYNC_STALE_DROP);
    CHECK(q.in_flight == 2u);

    /* Device lost -> recover device. */
    sf_async_on_device_lost(&q, &life);
    CHECK(life.state == SF_LIFE_FAULTED && !sf_async_recover_device(NULL, &life));
    CHECK(sf_async_recover_device(&q, &life) && life.state == SF_LIFE_ACTIVE && q.healthy == 1u && q.in_flight == 0u);
}

static void test_telemetry_dma_antitear_and_wrap(void) {
    _Alignas(4) unsigned char spec_buf[512] = {0};
    _Alignas(4) unsigned char dma_snap[512] = {0};
    WsgSpectrumHeader hdr;
    float rta1[8] = {-10, -20, -30, -40, -50, -60, -70, -80};
    float out_rta[8] = {0};
    size_t n = wsg_spectrum_write(spec_buf, sizeof(spec_buf), 1u, 5u, WSG_TELEM_FLAG_RTA,
                                  WSG_SPECTRUM_FMT_F32, 1u, NULL, NULL, 0u, -2.f,
                                  8u, rta1, 0u, NULL, 0u, NULL);
    CHECK(n == sizeof(WsgSpectrumHeader) + 32u + 4u);
    CHECK(wsg_spectrum_read_checked(spec_buf, n, 5u, 0u, &hdr, out_rta, 8u, NULL, 0u, NULL, 0u) == WSG_TELEM_OK);
    CHECK(hdr.seq == 2u && out_rta[7] == -80.f);

    /* Simulate a forward DMA snapshot that read head.seq == 2 before frame 2 started,
     * while frame 2 pre-invalidated tail.seq_commit to odd (3) before finishing payload. */
    memcpy(dma_snap, spec_buf, n);
    {
        const uint32_t odd_in_flight = 3u;
        memcpy(dma_snap + n - sizeof(uint32_t), &odd_in_flight, sizeof(uint32_t));
    }
    CHECK(wsg_spectrum_read_checked(dma_snap, n, 5u, 0u, &hdr, out_rta, 8u, NULL, 0u, NULL, 0u) == WSG_TELEM_ERR_TORN);

    /* Verify 32-bit ++seq rollover across 0xFFFFFFFE -> 0xFFFFFFFF -> 0 -> 1 produces no duplicate 2. */
    CHECK(wsg_telemetry_encode_seq(0xFFFFFFFEu) == 0xFFFFFFFEu);
    CHECK(wsg_telemetry_encode_seq(0xFFFFFFFFu) == 0u);
    CHECK(wsg_telemetry_encode_seq(0u) == 0u);
    CHECK(wsg_telemetry_encode_seq(1u) == 2u);
    CHECK(wsg_telemetry_seq_is_newer(2u, 0xFFFFFFFEu) == 1);
}

static void test_unaligned_frame(void) {
    _Alignas(4) unsigned char raw[WSG_TELEMETRY_BYTES + 2] = {0};
    WsgTelemetryFrame out;
    unsigned char *dst = raw + 1;
    wsg_telemetry_write(dst, 7, 3, 0, 0, NULL, NULL, 0, -6.f, 0, NULL);
    CHECK(wsg_telemetry_read_checked(dst, sizeof(out), 3, 0, &out) == WSG_TELEM_OK);
    CHECK(out.seq == 14 && out.seq_commit == 14 && out.gr_db == -6.f);
    CHECK(raw[0] == 0 && raw[sizeof(raw) - 1] == 0);
    dst[offsetof(WsgTelemetryFrame, seq_commit)] ^= 1;
    CHECK(wsg_telemetry_read_checked(dst, sizeof(out), 3, 0, &out) == WSG_TELEM_ERR_TORN);
    CHECK(out.seq_commit == 14);
}

enum { iterations = 50000 };
static uint32_t meter[WSG_TELEMETRY_WORDS], compute[WSG_COMPUTE_WORDS];

static void publish(uint32_t n) {
    const float peak = (float)n;
    float bins[WSG_TELEMETRY_RTA_BINS];
    for (size_t j = 0; j < WSG_TELEMETRY_RTA_BINS; ++j) bins[j] = -peak / 1024.f;
    wsg_telemetry_write(meter, n, n, WSG_TELEM_FLAG_PEAK | WSG_TELEM_FLAG_RTA,
                        1, &peak, NULL, 0, -peak, WSG_TELEMETRY_RTA_BINS, bins);
    WsgComputeTelemetryV1 c = {.epoch = n, .topology = 1, .fault_event_count = n};
    wsg_compute_publish(compute, &c);
}

static void *producer(void *unused) {
    (void)unused;
    for (uint32_t n = 2; n <= iterations; ++n) publish(n);
    return NULL;
}

/* Overlap can reject a read. Every accepted frame must match its own sequence,
 * even when the other telemetry stream has already advanced. */
static void check_frames(uint32_t expected) {
    WsgTelemetryFrame m;
    WsgComputeTelemetryV1 c;
    int rc = wsg_telemetry_read_checked(meter, sizeof(meter), expected, 0, &m);
    if (rc == WSG_TELEM_OK) {
        CHECK(m.seq == 2 * m.epoch && m.seq_commit == m.seq);
        CHECK(m.peak[0] == (float)m.epoch && m.gr_db == -m.peak[0]);
        CHECK(m.rta_count == WSG_TELEMETRY_RTA_BINS);
        for (size_t j = 0; j < m.rta_count; ++j) CHECK(m.rta_db[j] == -m.peak[0] / 1024.f);
    } else CHECK(!expected && rc == WSG_TELEM_ERR_TORN);
    rc = wsg_compute_read(compute, sizeof(compute), expected, 0, &c);
    if (rc == WSG_TELEM_OK) {
        CHECK(c.seq == 2 * c.epoch && c.seq_commit == c.seq && c.fault_event_count == c.epoch);
    } else CHECK(!expected && rc == WSG_TELEM_ERR_TORN);
}

int main(void) {
    pthread_t thread;
    test_unaligned_samples();
    test_c11_stepper_and_latency();
    test_async_recovery_and_revoked_reclaim();
    test_telemetry_dma_antitear_and_wrap();
    test_unaligned_frame();
    publish(1);
    check_frames(1);
    CHECK(pthread_create(&thread, NULL, producer, NULL) == 0);
    for (unsigned i = 0; i < iterations; ++i) check_frames(0);
    CHECK(pthread_join(thread, NULL) == 0);
    check_frames(iterations);
    return 0;
}
