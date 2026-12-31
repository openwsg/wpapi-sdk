#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "native/wsg_async.h"
#include "native/wsg_latency.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static SfResourceLifetime active(uint64_t instance) {
    SfResourceLifetime life;
    sf_life_init(&life, instance, 0, 0, 0);
    CHECK(sf_life_prepare(&life) && sf_life_activate(&life));
    return life;
}

static SfAsyncTicket submit(SfAsyncQueue *q, SfResourceLifetime *life, SfTaskIdentity id) {
    SfAsyncTicket t;
    CHECK(sf_async_submit_ticket(q, life, id, &t) == SF_ASYNC_ACCEPTED);
    return t;
}

static void test_interval(void) {
    SfResourceLifetime life = active(1);
    SfAsyncQueue q;
    CHECK(sf_async_init(&q, SF_DATA_WAVEFORM, 2, 0, 0, 0));
    SfAsyncTicket t = submit(&q, &life, sf_life_make_id_ex(&life, 1, 0, 0, 8, 8, 8, 16));
    CHECK(sf_async_deliver_ticket(&q, &life, t, life.history_gen, 0.25, 0, 1) == SF_ASYNC_ACCEPTED);
    SfAsyncOutcome ret = sf_async_poll_and_consume(&q, &life, SF_ASYNC_MAX_SLOTS, 8, NULL);
    int accepted = sf_async_compute_valid(&q, &life, ret);
    ret = sf_async_poll_and_consume(&q, &life, SF_ASYNC_MAX_SLOTS, 16, NULL);
    int expired = sf_async_compute_valid(&q, &life, ret);
    sf_life_bump_model(&life);
    sf_async_revoke_all(&q);
    ret = sf_async_poll_and_consume(&q, &life, SF_ASYNC_MAX_SLOTS, 24, NULL);
    int revoked = sf_async_compute_valid(&q, &life, ret);
    printf("valid at s=8: %d, s=16: %d, after model bump+revoke: %d\n", accepted, expired, revoked);
    CHECK(accepted && !expired && !revoked);
}

static void test_wrap(void) {
    const uint64_t half = UINT64_MAX / 2u;
    CHECK(sf_async_seq_after(half, UINT64_MAX) && !sf_async_seq_after(UINT64_MAX, half));
    CHECK(!sf_async_seq_after(half + 1u, UINT64_MAX) && sf_async_seq_after(UINT64_MAX, half + 1u));
    SfResourceLifetime life = active(2);
    SfAsyncQueue q;
    CHECK(sf_async_init(&q, SF_DATA_WAVEFORM, 4, 0, 0, 0));
    q.slots[0].slot_gen = UINT32_MAX;
    q.next_token = UINT64_MAX;
    SfAsyncTicket old = submit(&q, &life, sf_life_make_id(&life, UINT64_MAX - 2, 0, 0, 1, 8));
    CHECK(old.slot_gen == 1 && old.token == 1);
    SfAsyncTicket future = submit(&q, &life, sf_life_make_id_ex(&life, UINT64_MAX - 1, old.seq,
                                                               0, 1, 16, 16, 24));
    CHECK(sf_async_deliver_ticket(&q, &life, future, 1, 9, 0, 1) == SF_ASYNC_ACCEPTED);
    SfAsyncTicket a = submit(&q, &life, sf_life_make_id(&life, UINT64_MAX, future.seq, 1, 1, 8));
    SfAsyncTicket b = submit(&q, &life, sf_life_make_id(&life, 1, a.seq, 2, 1, 8));
    CHECK(sf_async_deliver_ticket(&q, &life, b, 1, 2, 0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_deliver_ticket(&q, &life, a, 1, 1, 0, 1) == SF_ASYNC_ACCEPTED);
    uint64_t seq;
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 8, &seq) == SF_ASYNC_ACCEPTED && seq == a.seq);
    // A superseded completion releases its slot before its scheduled window.
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 8, &seq) == SF_ASYNC_ACCEPTED && seq == b.seq);
    CHECK(q.slots[future.slot].state == SF_JOB_FREE);
    CHECK(q.max_submitted_seq == 1);
    // An older job fails after a newer result committed. It cannot force bypass.
    CHECK(sf_async_deliver_ticket(&q, &life, old, 1, 0, 0, 0) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 8, &seq) == SF_ASYNC_STALE_DROP && !seq);
    CHECK(q.healthy && q.live_value == 2 && !q.in_flight && !life.in_flight);
}

static void test_waveform_full(void) {
    SfResourceLifetime life = active(7);
    SfAsyncQueue q;
    CHECK(sf_async_init(&q, SF_DATA_WAVEFORM, 1, 0, 0, 0));
    SfAsyncTicket t = submit(&q, &life, sf_life_make_id_ex(&life, 1, UINT64_MAX, 0, 8, 8, 8, 16));
    CHECK(sf_async_deliver_ticket(&q, &life, t, 1, 5, 0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 8, NULL) == SF_ASYNC_ACCEPTED);
    t = submit(&q, &life, sf_life_make_id_ex(&life, 2, 1, 8, 8, 16, 16, 24));

    // A replay from before rollover cannot silence the current interval.
    SfAsyncTicket denied;
    SfTaskIdentity old = sf_life_make_id(&life, UINT64_MAX, UINT64_MAX - 1, 0, 1, 8);
    CHECK(sf_async_submit_ticket(&q, &life, old, &denied) == SF_ASYNC_QUEUE_FULL);
    CHECK(!denied.token && q.live_value == 5 && sf_async_range_valid(&q, &life, 8, 8));
    CHECK(!q.fault_seq_watermark && q.in_flight == 1 && life.in_flight == 1);

    SfTaskIdentity next = sf_life_make_id_ex(&life, 3, 2, 16, 8, 24, 24, 32);
    CHECK(sf_async_submit_ticket(&q, &life, next, &denied) == SF_ASYNC_QUEUE_FULL);
    CHECK(!denied.token && !q.healthy && q.live_value == 0 && q.fault_seq_watermark == 3);
    CHECK(sf_async_deliver_ticket(&q, &life, t, 1, 6, 0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 16, NULL) == SF_ASYNC_STALE_DROP);
    CHECK(!q.healthy && !q.in_flight && !life.in_flight);
}

static void test_stateful_wrap(void) {
    SfResourceLifetime life = active(6);
    SfAsyncQueue q;
    CHECK(sf_async_init(&q, SF_DATA_STATEFUL, 2, 0, 0, 0));
    q.last_accepted_seq = UINT64_MAX - 1;
    SfAsyncTicket a = submit(&q, &life, sf_life_make_id(&life, UINT64_MAX, q.last_accepted_seq, 0, 1, 4));
    SfAsyncTicket b = submit(&q, &life, sf_life_make_id(&life, 1, a.seq, 1, 1, 4));
    CHECK(sf_async_deliver_ticket(&q, &life, b, 1, 0, 2, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_deliver_ticket(&q, &life, a, 1, 0, 1, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 2, NULL) == SF_ASYNC_ACCEPTED);
    CHECK(q.accepted_count == 2 && q.live_history == 2);
    // The sequence is contiguous but input sample 2 is missing.
    SfAsyncTicket gap = submit(&q, &life, sf_life_make_id(&life, 2, b.seq, 3, 1, 4));
    CHECK(sf_async_deliver_ticket(&q, &life, gap, 1, 0, 3, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 4, NULL) == SF_ASYNC_GAP_FAULT);
    CHECK(!q.healthy && q.live_history == 2);
}

static void test_control(void) {
    SfResourceLifetime life = active(3), other = active(4);
    SfAsyncQueue q;
    CHECK(sf_async_init(&q, SF_DATA_CONTROL, 2, 8, 0, 0));
    life.model_gen = life.history_gen = UINT64_MAX;
    SfAsyncTicket t = submit(&q, &life, sf_life_make_id(&life, 1, 0, 0, 8, 8));
    CHECK(sf_async_deliver_ticket(&q, &other, t, UINT64_MAX, 5, 0, 1) == SF_ASYNC_STALE_DROP);
    CHECK(q.in_flight == 1 && life.in_flight == 1 && !other.in_flight);
    CHECK(sf_async_deliver_ticket(&q, &life, t, UINT64_MAX, 1, 0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 8, NULL) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 16, NULL) == SF_ASYNC_HELD);
    CHECK(sf_async_range_valid(&q, &life, 15, 2) && !sf_async_range_valid(&q, &life, 15, 3));

    t = submit(&q, &life, sf_life_make_id(&life, 2, 1, 8, 8, 24));
    sf_life_bump_model(&life);
    CHECK(life.model_gen == 1 && life.history_gen == 1);
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 16, NULL) == SF_ASYNC_NONE);
    CHECK(sf_async_deliver_ticket(&q, &life, t, UINT64_MAX, 2, 0, 1) == SF_ASYNC_STALE_DROP);
    CHECK(!life.in_flight && !q.in_flight);
    t = submit(&q, &life, sf_life_make_id(&life, 3, 2, 16, 8, 24));
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 20, NULL) == SF_ASYNC_NONE);
    CHECK(sf_async_deliver_ticket(&q, &life, t, 1, 3, 0, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 2, 24, NULL) == SF_ASYNC_ACCEPTED);
    CHECK(q.healthy && q.live_value == 3 && !q.expired_faults);
}

static void test_values(void) {
    SfResourceLifetime life = active(5);
    SfAsyncQueue q;
#ifndef __cplusplus
    CHECK(!sf_async_init(&q, (SfDataClass)4, 1, 8, 1, 2));
#endif
    CHECK(!sf_async_init(&q, SF_DATA_CONTROL, 1, 8, INFINITY, 2));
    CHECK(sf_async_init(&q, SF_DATA_CONTROL, 1, 8, 1, 2));
    SfAsyncTicket t = submit(&q, &life, sf_life_make_id(&life, UINT64_MAX, 0, 0, 1, 1));
    CHECK(sf_async_deliver_ticket_ex(&q, &life, t, 1, 1, 3, NAN, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 1, NULL) == SF_ASYNC_STALE_DROP);
    CHECK(!q.healthy && q.live_value == 1 && q.live_history == 2);
    t = submit(&q, &life, sf_life_make_id(&life, 1, UINT64_MAX, 1, 1, 2));
    const uint64_t subnormal_bits = 1;
    double subnormal;
    memcpy(&subnormal, &subnormal_bits, sizeof(subnormal));
    CHECK(sf_async_deliver_ticket(&q, &life, t, 1, subnormal, -subnormal, 1) == SF_ASYNC_ACCEPTED);
    CHECK(sf_async_poll_and_consume(&q, &life, 1, 2, NULL) == SF_ASYNC_ACCEPTED);
    const double zero = 0;
    CHECK(q.healthy && !memcmp(&q.live_value, &zero, sizeof(zero)));
    CHECK(!memcmp(&q.live_history, &zero, sizeof(zero)));
}

static void test_delay(void) {
#ifdef __cplusplus
    static_assert(wsg_round_delay_samples(0x1.fffffffffffffp-2) == 0);
    static_assert(wsg_round_delay_samples(0.5) == 1);
#endif
    WsgDelayPlan plan;
    CHECK(wsg_make_delay_plan(0x1.fffffffffffffp-2, &plan) && plan.reported == 0);
    CHECK(wsg_make_delay_plan(0.5, &plan) && plan.reported == 1);
    CHECK(wsg_make_delay_plan(INT32_MAX, &plan) && plan.reported == INT32_MAX);
    CHECK(!wsg_make_delay_plan(NAN, &plan) && !wsg_make_delay_plan(INFINITY, &plan));
    CHECK(plan.samples == INT32_MAX && plan.reported == INT32_MAX);
}

int main(void) {
    test_interval();
    test_wrap();
    test_waveform_full();
    test_stateful_wrap();
    test_control();
    test_values();
    test_delay();
    return 0;
}
