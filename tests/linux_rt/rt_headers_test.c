/* C11 public-header regressions. Link with -pthread -lm. */
#include "native/wsg_shared_pool.h"
#include "native/wsg_stepper.h"
#include "native/wsg_buffer_checks.h"
#include "native/wsg_compute_telemetry.h"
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
    test_unaligned_frame();
    publish(1);
    check_frames(1);
    CHECK(pthread_create(&thread, NULL, producer, NULL) == 0);
    for (unsigned i = 0; i < iterations; ++i) check_frames(0);
    CHECK(pthread_join(thread, NULL) == 0);
    check_frames(iterations);
    return 0;
}
