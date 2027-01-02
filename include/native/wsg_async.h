#ifndef WSG_NATIVE_ASYNC_H
#define WSG_NATIVE_ASYNC_H
/* OpenWSG Pure SoundGrid Server Async Compute & 4-Generation Lifetime Contract
 * Single-owner state machine on the RT owner thread (pair cross-thread workers
 * with a lock-free SPSC transport such as WsgMailbox, then deliver & poll on RT).
 * Give each live instance a distinct instance_gen. Generations and task sequences
 * skip zero; sample intervals [apply_start, apply_end) use a monotonic clock.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SfLifeState {
    SF_LIFE_UNPREPARED = 0,
    SF_LIFE_PREPARED   = 1,
    SF_LIFE_ACTIVE     = 2,
    SF_LIFE_SUSPENDED  = 3,
    SF_LIFE_RETIRING   = 4,
    SF_LIFE_DRAINING   = 5,
    SF_LIFE_RELEASED   = 6,
    SF_LIFE_FAULTED    = 7
} SfLifeState;

typedef struct SfTaskIdentity {
    uint64_t instance_gen;
    uint64_t binding_gen;
    uint64_t model_gen;
    uint64_t history_gen;
    uint64_t seq;
    uint64_t prev_seq;
    uint64_t input_start;
    uint64_t input_len;
    uint64_t deadline_sample;
    uint64_t apply_start;
    uint64_t apply_end;
} SfTaskIdentity;

typedef struct SfResourceLifetime {
    SfLifeState state;
    uint64_t instance_gen;
    uint64_t binding_gen;
    uint64_t model_gen;
    uint64_t history_gen;
    uint32_t in_flight;
    uint32_t callback_depth;
    uint32_t requires_async_teardown;
    uint32_t has_nonrt_teardown_hook;
    uint32_t preserve_history_on_suspend;
    uint32_t accept_submissions;
    uint32_t allow_history_write;
    uint32_t device_lost;
} SfResourceLifetime;

static inline void sf_life_init(SfResourceLifetime *l, uint64_t instance_gen,
                                uint32_t requires_async_teardown,
                                uint32_t has_nonrt_teardown_hook,
                                uint32_t preserve_history_on_suspend) {
    if (!l) return;
    l->state = SF_LIFE_UNPREPARED;
    l->instance_gen = instance_gen ? instance_gen : 1u;
    l->binding_gen = 1u;
    l->model_gen = 1u;
    l->history_gen = 1u;
    l->in_flight = 0u;
    l->callback_depth = 0u;
    l->requires_async_teardown = requires_async_teardown ? 1u : 0u;
    l->has_nonrt_teardown_hook = has_nonrt_teardown_hook ? 1u : 0u;
    l->preserve_history_on_suspend = preserve_history_on_suspend ? 1u : 0u;
    l->accept_submissions = 0u;
    l->allow_history_write = 0u;
    l->device_lost = 0u;
}

static inline int sf_life_prepare(SfResourceLifetime *l) {
    if (!l || l->state != SF_LIFE_UNPREPARED) return 0;
    l->state = SF_LIFE_PREPARED;
    return 1;
}

static inline int sf_life_activate(SfResourceLifetime *l) {
    if (!l) return 0;
    if (l->state != SF_LIFE_PREPARED && l->state != SF_LIFE_SUSPENDED) return 0;
    if (l->requires_async_teardown && !l->has_nonrt_teardown_hook) return 0;
    if (l->device_lost) return 0;
    l->state = SF_LIFE_ACTIVE;
    l->accept_submissions = 1u;
    l->allow_history_write = 1u;
    return 1;
}

static inline int sf_life_suspend(SfResourceLifetime *l) {
    if (!l || l->state != SF_LIFE_ACTIVE) return 0;
    l->state = SF_LIFE_SUSPENDED;
    l->accept_submissions = 0u;
    if (!l->preserve_history_on_suspend) {
        l->allow_history_write = 0u;
        if (!++l->history_gen) ++l->history_gen;
    }
    return 1;
}

static inline void sf_life_bump_binding(SfResourceLifetime *l) {
    if (!l) return;
    if (!++l->binding_gen) ++l->binding_gen;
    if (!++l->history_gen) ++l->history_gen;
}

static inline void sf_life_bump_model(SfResourceLifetime *l) {
    if (!l) return;
    if (!++l->model_gen) ++l->model_gen;
    if (!++l->history_gen) ++l->history_gen;
}

static inline void sf_life_bump_history(SfResourceLifetime *l) {
    if (!l) return;
    if (!++l->history_gen) ++l->history_gen;
}

static inline int sf_life_acquire_inflight(SfResourceLifetime *l) {
    if (!l || l->state != SF_LIFE_ACTIVE || !l->accept_submissions || l->device_lost) return 0;
    if (l->in_flight == UINT32_MAX) return 0;
    ++l->in_flight;
    return 1;
}

static inline void sf_life_release_inflight(SfResourceLifetime *l) {
    if (!l || !l->in_flight) return;
    --l->in_flight;
}

static inline void sf_life_mark_device_lost(SfResourceLifetime *l) {
    if (!l) return;
    l->device_lost = 1u;
    l->accept_submissions = 0u;
    l->allow_history_write = 0u;
    if (l->state == SF_LIFE_ACTIVE || l->state == SF_LIFE_SUSPENDED || l->state == SF_LIFE_PREPARED) {
        l->state = SF_LIFE_FAULTED;
    }
}

static inline int sf_life_identity_matches(const SfResourceLifetime *l, const SfTaskIdentity *id) {
    if (!l || !id) return 0;
    if (l->state != SF_LIFE_ACTIVE || !l->allow_history_write || l->device_lost) return 0;
    return id->instance_gen == l->instance_gen &&
           id->binding_gen  == l->binding_gen &&
           id->model_gen    == l->model_gen &&
           id->history_gen  == l->history_gen;
}

static inline SfTaskIdentity sf_life_make_id_ex(const SfResourceLifetime *l, uint64_t seq,
                                                uint64_t prev_seq, uint64_t input_start,
                                                uint64_t input_len, uint64_t deadline_sample,
                                                uint64_t apply_start, uint64_t apply_end) {
    SfTaskIdentity id = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    if (!l) return id;
    id.instance_gen = l->instance_gen;
    id.binding_gen = l->binding_gen;
    id.model_gen = l->model_gen;
    id.history_gen = l->history_gen;
    id.seq = seq;
    id.prev_seq = prev_seq;
    id.input_start = input_start;
    id.input_len = input_len;
    id.deadline_sample = deadline_sample;
    id.apply_start = apply_start;
    id.apply_end = apply_end;
    return id;
}

static inline SfTaskIdentity sf_life_make_id(const SfResourceLifetime *l, uint64_t seq,
                                             uint64_t prev_seq, uint64_t input_start,
                                             uint64_t input_len, uint64_t deadline_sample) {
    return sf_life_make_id_ex(l, seq, prev_seq, input_start, input_len, deadline_sample, 0u, 0u);
}

enum { SF_ASYNC_MAX_SLOTS = 16 };

typedef enum SfDataClass {
    SF_DATA_DISPLAY  = 0,
    SF_DATA_CONTROL  = 1,
    SF_DATA_STATEFUL = 2,
    SF_DATA_WAVEFORM = 3
} SfDataClass;

typedef enum SfAsyncSlotState {
    SF_JOB_FREE      = 0,
    SF_JOB_SUBMITTED = 1,
    SF_JOB_COMPLETED = 2,
    SF_JOB_FAILED    = 3,
    SF_JOB_ORPHANED  = 4
} SfAsyncSlotState;

typedef enum SfAsyncOutcome {
    SF_ASYNC_NONE          = 0,
    SF_ASYNC_ACCEPTED      = 1,
    SF_ASYNC_HELD          = 2,
    SF_ASYNC_STALE_DROP    = 3,
    SF_ASYNC_STALE         = 3,
    SF_ASYNC_DUPLICATE     = 4,
    SF_ASYNC_EXPIRED_FAULT = 5,
    SF_ASYNC_GAP_FAULT     = 6,
    SF_ASYNC_DEVICE_ERROR  = 7,
    SF_ASYNC_QUEUE_FULL    = 8,
    SF_ASYNC_BUDGET_DENIED = 9,
    SF_ASYNC_REJECTED      = 10,
    SF_ASYNC_UNAVAILABLE   = 11
} SfAsyncOutcome;

typedef struct SfAsyncTicket {
    uint32_t slot;
    uint32_t slot_gen;
    uint64_t seq;
    uint64_t instance_id;
    uint64_t token;
} SfAsyncTicket;

typedef struct SfAsyncSlot {
    SfAsyncSlotState state;
    SfTaskIdentity id;
    uint32_t slot_gen;
    uint64_t token;
    uint32_t revoked;
    uint32_t consumed;
    uint32_t completion_error;
    double result_value;
    double candidate_history;
    int values_finite;
} SfAsyncSlot;

typedef struct SfAsyncQueue {
    SfDataClass data_class;
    uint32_t capacity;
    uint64_t max_age_samples;
    uint64_t last_accepted_seq;
    uint64_t last_accepted_sample;
    uint64_t last_input_end;
    uint64_t last_apply_start;
    uint64_t last_apply_end;
    uint64_t last_polled_sample;
    uint64_t last_committed_instance_gen;
    uint64_t last_committed_binding_gen;
    uint64_t last_committed_model_gen;
    uint64_t last_committed_history_gen;
    uint64_t next_token;
    uint64_t max_submitted_seq;
    uint64_t fault_seq_watermark;
    uint32_t has_valid_value;
    uint32_t has_committed_range;
    uint32_t has_polled_sample;
    double live_value;
    double live_history;
    double safe_fallback_value;
    uint32_t healthy;
    uint32_t in_flight;
    uint32_t quarantined;
    uint32_t probe_cursor;
    uint32_t accepted_count;
    uint32_t stale_drops;
    uint32_t duplicate_drops;
    uint32_t rejected_deliveries;
    uint32_t expired_faults;
    uint32_t gap_faults;
    uint32_t queue_full_count;
    uint32_t coalesced_drops;
    SfAsyncSlot slots[SF_ASYNC_MAX_SLOTS];
} SfAsyncQueue;

static inline uint32_t sf_async_bump_slot_gen(uint32_t gen) {
    ++gen;
    if ((gen & 0x0FFFFFFFu) == 0u) ++gen;
    return gen;
}

static inline uint64_t sf_async_next_token(SfAsyncQueue *q) {
    ++q->next_token;
    if (q->next_token == 0u) ++q->next_token;
    return q->next_token;
}

/* Zero means no accepted sequence. Outstanding jobs must span less than half
 * the nonzero ring; UINT64_MAX -> 1 advances by exactly one. */
static inline uint64_t sf_async_seq_distance(uint64_t seq, uint64_t prev) {
    return seq - prev - (seq < prev);
}

static inline int sf_async_seq_after(uint64_t seq, uint64_t prev) {
    return seq && seq != prev && (!prev || sf_async_seq_distance(seq, prev) <= UINT64_MAX / 2u);
}

/* A superseded job cannot invalidate a newer commit, even if it fails or
 * times out. Stateful jobs instead have a strict predecessor check. */
static inline int sf_async_superseded(const SfAsyncQueue *q, uint64_t seq) {
    return q->data_class != SF_DATA_STATEFUL &&
           (!sf_async_seq_after(seq, q->last_accepted_seq) ||
            (!q->healthy && !sf_async_seq_after(seq, q->fault_seq_watermark)));
}

static inline int sf_async_double_is_finite(double v) {
    uint64_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return ((bits >> 52) & 0x7FFu) != 0x7FFu;
}

static inline double sf_async_flush_subnormal(double v) {
    uint64_t bits;
    memcpy(&bits, &v, sizeof(bits));
    return ((bits >> 52) & 0x7FFu) ? v : 0.0;
}

static inline void sf_async_recycle_slot(SfAsyncSlot *s) {
    s->slot_gen = sf_async_bump_slot_gen(s->slot_gen);
    s->token = 0u;
    s->state = SF_JOB_FREE;
    s->revoked = 0u;
    s->consumed = 0u;
    s->completion_error = 0u;
    s->result_value = 0.0;
    s->candidate_history = 0.0;
    s->values_finite = 0;
}

static inline void sf_async_mark_fault(SfAsyncQueue *q, uint64_t fault_seq) {
    if (q->data_class == SF_DATA_DISPLAY) return;
    if (q->data_class == SF_DATA_WAVEFORM) q->live_value = q->safe_fallback_value;
    else if (sf_async_seq_after(q->max_submitted_seq, fault_seq)) fault_seq = q->max_submitted_seq;
    if (q->healthy || sf_async_seq_after(fault_seq, q->fault_seq_watermark))
        q->fault_seq_watermark = fault_seq;
    q->healthy = 0u;
}

static inline int sf_async_init(SfAsyncQueue *q, SfDataClass data_class,
                                uint32_t capacity, uint64_t max_age_samples,
                                double initial_value, double initial_history) {
    if (!q || (unsigned)data_class > SF_DATA_WAVEFORM || !capacity || capacity > SF_ASYNC_MAX_SLOTS ||
        !sf_async_double_is_finite(initial_value) || !sf_async_double_is_finite(initial_history)) return 0;
    memset(q, 0, sizeof(*q));
    q->data_class = data_class;
    q->capacity = capacity;
    q->max_age_samples = max_age_samples;
    q->live_value = sf_async_flush_subnormal(initial_value);
    q->live_history = sf_async_flush_subnormal(initial_history);
    q->safe_fallback_value = 0.0;
    q->healthy = 1u;
    return 1;
}

static inline SfAsyncOutcome sf_async_submit_ticket(SfAsyncQueue *q, SfResourceLifetime *life,
                                                    SfTaskIdentity id, SfAsyncTicket *out_ticket) {
    if (out_ticket) memset(out_ticket, 0, sizeof(*out_ticket));
    if (!q || !life || !out_ticket) return SF_ASYNC_DEVICE_ERROR;
    if (life->device_lost || life->state == SF_LIFE_FAULTED) return SF_ASYNC_UNAVAILABLE;
    if (!life->accept_submissions || life->state != SF_LIFE_ACTIVE ||
        !sf_life_identity_matches(life, &id)) {
        return SF_ASYNC_STALE_DROP;
    }
    if (!id.seq || id.input_len > UINT64_MAX - id.input_start ||
        id.apply_end < id.apply_start || (id.apply_start > 0u && id.apply_end == id.apply_start)) {
        return SF_ASYNC_REJECTED;
    }
    uint32_t slot_idx = q->capacity;
    for (uint32_t i = 0; i < q->capacity; ++i) {
        if (q->slots[i].state == SF_JOB_FREE) { slot_idx = i; break; }
    }
    if (slot_idx == q->capacity) {
        /* Reclaim an already-revoked in-flight slot (e.g. overwritten by a latest-only
         * transport where the worker will never deliver). Bumping slot_gen + 64-bit
         * token fences any delayed stale delivery without touching the new occupant. */
        for (uint32_t i = 0; i < q->capacity; ++i) {
            if (q->slots[i].state == SF_JOB_SUBMITTED && q->slots[i].revoked) {
                if (q->in_flight) --q->in_flight;
                sf_life_release_inflight(life);
                sf_async_recycle_slot(&q->slots[i]);
                slot_idx = i;
                break;
            }
        }
    }
    if (slot_idx == q->capacity) {
        ++q->queue_full_count;
        if (q->data_class == SF_DATA_STATEFUL ||
            (q->data_class == SF_DATA_WAVEFORM && !sf_async_superseded(q, id.seq))) {
            sf_async_mark_fault(q, id.seq);
        }
        return SF_ASYNC_QUEUE_FULL;
    }
    if (!sf_life_acquire_inflight(life)) return SF_ASYNC_STALE_DROP;
    SfAsyncSlot *s = &q->slots[slot_idx];
    uint32_t next_gen = sf_async_bump_slot_gen(s->slot_gen);
    uint64_t next_tok = sf_async_next_token(q);
    memset(s, 0, sizeof(*s));
    s->state = SF_JOB_SUBMITTED;
    s->id = id;
    s->slot_gen = next_gen;
    s->token = next_tok;
    if (sf_async_seq_after(id.seq, q->max_submitted_seq)) q->max_submitted_seq = id.seq;
    ++q->in_flight;
    out_ticket->slot = slot_idx;
    out_ticket->slot_gen = next_gen;
    out_ticket->seq = id.seq;
    out_ticket->instance_id = id.instance_gen;
    out_ticket->token = next_tok;
    return SF_ASYNC_ACCEPTED;
}

static inline void sf_async_revoke_all(SfAsyncQueue *q) {
    if (!q) return;
    for (uint32_t i = 0; i < q->capacity; ++i) {
        SfAsyncSlot *s = &q->slots[i];
        if (s->state == SF_JOB_SUBMITTED) {
            s->revoked = 1u;
        } else if (s->state == SF_JOB_COMPLETED || s->state == SF_JOB_FAILED) {
            sf_async_recycle_slot(s);
        }
    }
    q->last_accepted_seq = 0u;
    q->max_submitted_seq = 0u;
    q->fault_seq_watermark = 0u;
    q->has_valid_value = 0u;
    q->has_committed_range = 0u;
    q->last_apply_start = 0u;
    q->last_apply_end = 0u;
    q->healthy = 1u;
}

static inline SfAsyncOutcome sf_async_deliver_ticket_ex(SfAsyncQueue *q, SfResourceLifetime *life,
                                                        SfAsyncTicket ticket, uint64_t delivery_gen,
                                                        int device_ok, double result_value,
                                                        double candidate_history, int values_finite) {
    if (!q || !life) return SF_ASYNC_DEVICE_ERROR;
    if (life->device_lost || life->state == SF_LIFE_FAULTED) {
        ++q->rejected_deliveries;
        return SF_ASYNC_UNAVAILABLE;
    }
    if (ticket.slot >= SF_ASYNC_MAX_SLOTS || ticket.slot >= q->capacity ||
        ticket.token == 0u || ticket.slot_gen == 0u) {
        ++q->rejected_deliveries;
        ++q->stale_drops;
        return SF_ASYNC_STALE_DROP;
    }
    SfAsyncSlot *s = &q->slots[ticket.slot];
    if (s->state == SF_JOB_ORPHANED) {
        ++q->rejected_deliveries;
        return SF_ASYNC_UNAVAILABLE;
    }
    if (life->state == SF_LIFE_RELEASED || life->state == SF_LIFE_UNPREPARED ||
        life->state == SF_LIFE_PREPARED) {
        ++q->rejected_deliveries;
        ++q->stale_drops;
        return SF_ASYNC_STALE_DROP;
    }
    if (s->state != SF_JOB_SUBMITTED) {
        ++q->rejected_deliveries;
        ++q->duplicate_drops;
        return SF_ASYNC_DUPLICATE;
    }
    if (s->slot_gen != ticket.slot_gen ||
        s->token != ticket.token ||
        s->id.seq != ticket.seq ||
        s->id.instance_gen != ticket.instance_id ||
        life->instance_gen != ticket.instance_id ||
        s->id.history_gen != delivery_gen) {
        ++q->rejected_deliveries;
        ++q->stale_drops;
        return SF_ASYNC_STALE_DROP;
    }
    if (q->in_flight) --q->in_flight;
    sf_life_release_inflight(life);
    if (s->revoked || !sf_life_identity_matches(life, &s->id)) {
        sf_async_recycle_slot(s);
        ++q->rejected_deliveries;
        ++q->stale_drops;
        return SF_ASYNC_STALE_DROP;
    }
    s->slot_gen = sf_async_bump_slot_gen(s->slot_gen);
    s->token = 0u;
    /* The worker's flag also covers external payloads. Check both local
     * scalars independently before they can become live DSP state. */
    s->values_finite = values_finite && sf_async_double_is_finite(result_value) &&
                       sf_async_double_is_finite(candidate_history);
    s->result_value = sf_async_flush_subnormal(result_value);
    s->candidate_history = sf_async_flush_subnormal(candidate_history);
    s->completion_error = device_ok ? 0u : 1u;
    s->state = device_ok ? SF_JOB_COMPLETED : SF_JOB_FAILED;
    return SF_ASYNC_ACCEPTED;
}

static inline SfAsyncOutcome sf_async_deliver_ticket(SfAsyncQueue *q, SfResourceLifetime *life,
                                                     SfAsyncTicket ticket, uint64_t delivery_gen,
                                                     double value, double history, int ok) {
    return sf_async_deliver_ticket_ex(q, life, ticket, delivery_gen, ok, value, history, 1);
}

static inline void sf_async_on_device_lost(SfAsyncQueue *q, SfResourceLifetime *life) {
    if (!q || !life) return;
    sf_life_mark_device_lost(life);
    q->healthy = 0u;
    if (sf_async_seq_after(q->max_submitted_seq, q->fault_seq_watermark))
        q->fault_seq_watermark = q->max_submitted_seq;
    if (q->data_class == SF_DATA_WAVEFORM) q->live_value = q->safe_fallback_value;
    for (uint32_t i = 0; i < q->capacity; ++i) {
        SfAsyncSlot *s = &q->slots[i];
        if (s->state == SF_JOB_SUBMITTED) {
            s->state = SF_JOB_ORPHANED;
            s->revoked = 1u;
            s->slot_gen = sf_async_bump_slot_gen(s->slot_gen);
            s->token = 0u;
            if (q->in_flight) --q->in_flight;
            ++q->quarantined;
            sf_life_release_inflight(life);
        } else if (s->state == SF_JOB_COMPLETED || s->state == SF_JOB_FAILED) {
            sf_async_recycle_slot(s);
        }
    }
}

static inline int sf_async_recover_device(SfAsyncQueue *q, SfResourceLifetime *life) {
    if (!q || !life) return 0;
    if (life->state == SF_LIFE_RELEASED || life->state == SF_LIFE_UNPREPARED) return 0;
    life->device_lost = 0u;
    life->in_flight = 0u;
    sf_life_bump_binding(life);
    life->state = SF_LIFE_ACTIVE;
    life->accept_submissions = 1u;
    life->allow_history_write = 1u;
    for (uint32_t i = 0; i < q->capacity; ++i) {
        if (q->slots[i].state != SF_JOB_FREE) {
            sf_async_recycle_slot(&q->slots[i]);
        }
    }
    q->in_flight = 0u;
    q->last_accepted_seq = 0u;
    q->max_submitted_seq = 0u;
    q->fault_seq_watermark = 0u;
    q->has_valid_value = 0u;
    q->has_committed_range = 0u;
    q->last_apply_start = 0u;
    q->last_apply_end = 0u;
    q->healthy = 1u;
    return 1;
}

static inline int sf_async_commit_current(const SfAsyncQueue *q, const SfResourceLifetime *life) {
    return q->has_valid_value && q->has_committed_range && q->healthy &&
           life->state == SF_LIFE_ACTIVE && life->allow_history_write && !life->device_lost &&
           q->last_committed_instance_gen == life->instance_gen &&
           q->last_committed_binding_gen == life->binding_gen &&
           q->last_committed_model_gen == life->model_gen &&
           q->last_committed_history_gen == life->history_gen;
}

static inline SfAsyncOutcome sf_async_poll_and_consume(SfAsyncQueue *q,
                                                       const SfResourceLifetime *life,
                                                       uint32_t max_probes,
                                                       uint64_t current_sample,
                                                       uint64_t *out_accepted_seq) {
    if (out_accepted_seq) *out_accepted_seq = 0u;
    if (!q || !life) return SF_ASYNC_DEVICE_ERROR;
    q->last_polled_sample = current_sample;
    q->has_polled_sample = 1u;
    if (life->device_lost || life->state == SF_LIFE_FAULTED) return SF_ASYNC_UNAVAILABLE;
    uint32_t probes_left = max_probes;
    SfAsyncOutcome last_outcome = SF_ASYNC_NONE;
    for (uint32_t pass = 0; pass < q->capacity && probes_left; ++pass) {
        uint32_t best = q->capacity;
        for (uint32_t i = 0; i < q->capacity; ++i) {
            const SfAsyncSlot *s = &q->slots[i];
            if (s->state != SF_JOB_COMPLETED && s->state != SF_JOB_FAILED) continue;
            if (s->state == SF_JOB_COMPLETED && !s->revoked && current_sample < s->id.apply_start &&
                current_sample <= s->id.deadline_sample && sf_life_identity_matches(life, &s->id) &&
                !sf_async_superseded(q, s->id.seq)) {
                continue;
            }
            if (best == q->capacity || sf_async_seq_after(q->slots[best].id.seq, s->id.seq)) best = i;
        }
        if (best == q->capacity) break;
        --probes_left;
        SfAsyncSlot *s = &q->slots[best];
        if (s->consumed) {
            ++q->duplicate_drops;
            sf_async_recycle_slot(s);
            last_outcome = SF_ASYNC_DUPLICATE;
            continue;
        }
        s->consumed = 1u;
        if (s->revoked || !sf_life_identity_matches(life, &s->id) || sf_async_superseded(q, s->id.seq)) {
            ++q->stale_drops;
            sf_async_recycle_slot(s);
            last_outcome = SF_ASYNC_STALE_DROP;
            continue;
        }
        if (s->state == SF_JOB_FAILED) {
            const uint64_t fseq = s->id.seq;
            sf_async_recycle_slot(s);
            sf_async_mark_fault(q, fseq);
            last_outcome = SF_ASYNC_DEVICE_ERROR;
            continue;
        }
        if (!s->values_finite) {
            const uint64_t fseq = s->id.seq;
            ++q->stale_drops;
            sf_async_recycle_slot(s);
            sf_async_mark_fault(q, fseq);
            last_outcome = SF_ASYNC_STALE_DROP;
            continue;
        }
        if (s->id.apply_end < s->id.apply_start ||
            (s->id.apply_start > 0u && s->id.apply_end == s->id.apply_start)) {
            ++q->rejected_deliveries;
            ++q->stale_drops;
            sf_async_recycle_slot(s);
            last_outcome = SF_ASYNC_REJECTED;
            continue;
        }
        if (current_sample > s->id.deadline_sample ||
            (s->id.apply_end > s->id.apply_start && current_sample >= s->id.apply_end)) {
            const uint64_t fseq = s->id.seq;
            ++q->expired_faults;
            sf_async_recycle_slot(s);
            sf_async_mark_fault(q, fseq);
            last_outcome = SF_ASYNC_EXPIRED_FAULT;
            continue;
        }
        const uint64_t cand_input_end = s->id.input_start + s->id.input_len;
        const int new_stateful_gen =
            (s->id.prev_seq == 0u) &&
            (!q->has_valid_value ||
             q->last_committed_instance_gen != s->id.instance_gen ||
             q->last_committed_binding_gen != s->id.binding_gen ||
             q->last_committed_model_gen != s->id.model_gen ||
             q->last_committed_history_gen != s->id.history_gen);
        const uint64_t distance = new_stateful_gen
                                      ? 1u
                                      : sf_async_seq_distance(s->id.seq, q->last_accepted_seq);
        if (q->data_class == SF_DATA_STATEFUL) {
            if (!new_stateful_gen) {
                int range_gap = sf_async_commit_current(q, life) && s->id.input_start != q->last_input_end;
                if (!q->healthy || s->id.prev_seq != q->last_accepted_seq || distance != 1u || range_gap) {
                    const uint64_t fseq = s->id.seq;
                    ++q->gap_faults;
                    sf_async_recycle_slot(s);
                    sf_async_mark_fault(q, fseq);
                    last_outcome = SF_ASYNC_GAP_FAULT;
                    continue;
                }
            }
        } else {
            if (q->data_class == SF_DATA_CONTROL) {
                if (current_sample < cand_input_end ||
                    (current_sample - cand_input_end) > q->max_age_samples) {
                    const uint64_t fseq = s->id.seq;
                    ++q->expired_faults;
                    sf_async_recycle_slot(s);
                    sf_async_mark_fault(q, fseq);
                    last_outcome = SF_ASYNC_EXPIRED_FAULT;
                    continue;
                }
            }
            if (q->data_class == SF_DATA_DISPLAY && q->has_valid_value) {
                q->coalesced_drops += (uint32_t)(distance - 1u);
            }
        }
        q->live_value = s->result_value;
        q->live_history = s->candidate_history;
        q->last_accepted_seq = s->id.seq;
        q->last_accepted_sample = current_sample;
        q->last_input_end = cand_input_end;
        q->last_apply_start = s->id.apply_start;
        q->last_apply_end = s->id.apply_end;
        q->last_committed_instance_gen = s->id.instance_gen;
        q->last_committed_binding_gen = s->id.binding_gen;
        q->last_committed_model_gen = s->id.model_gen;
        q->last_committed_history_gen = s->id.history_gen;
        q->has_committed_range = 1u;
        q->has_valid_value = 1u;
        q->healthy = 1u;
        ++q->accepted_count;
        if (out_accepted_seq) *out_accepted_seq = s->id.seq;
        sf_async_recycle_slot(s);
        last_outcome = SF_ASYNC_ACCEPTED;
    }
    if (q->in_flight > 0u) {
        uint32_t start = q->probe_cursor % q->capacity;
        for (uint32_t k = 0; k < q->capacity; ++k) {
            uint32_t idx = (start + k) % q->capacity;
            SfAsyncSlot *s = &q->slots[idx];
            if (s->state == SF_JOB_SUBMITTED && !s->revoked) {
                if (probes_left == 0u) break;
                --probes_left;
                q->probe_cursor = (idx + 1u) % q->capacity;
                if (!sf_life_identity_matches(life, &s->id) || sf_async_superseded(q, s->id.seq)) {
                    s->revoked = 1u;
                    continue;
                }
                int overdue = (current_sample > s->id.deadline_sample) ||
                              (s->id.apply_end > s->id.apply_start && current_sample >= s->id.apply_end);
                if (overdue) {
                    s->revoked = 1u;
                    ++q->expired_faults;
                    sf_async_mark_fault(q, s->id.seq);
                    last_outcome = SF_ASYNC_EXPIRED_FAULT;
                }
            }
        }
    }
    if (q->data_class == SF_DATA_CONTROL && sf_async_commit_current(q, life)) {
        if (current_sample < q->last_input_end ||
            (current_sample - q->last_input_end) > q->max_age_samples) {
            if (last_outcome != SF_ASYNC_EXPIRED_FAULT) ++q->expired_faults;
            sf_async_mark_fault(q, q->max_submitted_seq);
            return SF_ASYNC_EXPIRED_FAULT;
        }
        if (last_outcome == SF_ASYNC_NONE) return SF_ASYNC_HELD;
    }
    return last_outcome;
}

static inline int sf_async_range_valid(const SfAsyncQueue *q,
                                       const SfResourceLifetime *life,
                                       uint64_t need_start,
                                       uint64_t need_frames) {
    if (!q || !life || !need_frames || need_frames - 1u > UINT64_MAX - need_start ||
        !sf_async_commit_current(q, life)) return 0;
    switch (q->data_class) {
        case SF_DATA_WAVEFORM:
        case SF_DATA_STATEFUL:
            if (q->last_apply_end > q->last_apply_start) {
                return need_start >= q->last_apply_start && need_start < q->last_apply_end &&
                       q->last_apply_end - need_start >= need_frames;
            }
            return q->data_class == SF_DATA_STATEFUL ||
                   (need_frames == 1u && need_start == q->last_accepted_sample);
        case SF_DATA_CONTROL:
            return need_start >= q->last_input_end &&
                   need_start - q->last_input_end + (need_frames - 1u) <= q->max_age_samples;
        case SF_DATA_DISPLAY:
        default:
            return 1;
    }
}

static inline int sf_async_compute_valid(const SfAsyncQueue *q,
                                         const SfResourceLifetime *life,
                                         SfAsyncOutcome last_outcome) {
    if (!q || !life || !q->has_polled_sample) return 0;
    if (last_outcome == SF_ASYNC_EXPIRED_FAULT ||
        last_outcome == SF_ASYNC_GAP_FAULT ||
        last_outcome == SF_ASYNC_DEVICE_ERROR ||
        last_outcome == SF_ASYNC_UNAVAILABLE) {
        return 0;
    }
    return sf_async_range_valid(q, life, q->last_polled_sample, 1u);
}

#ifdef __cplusplus
}
#endif
#endif /* WSG_NATIVE_ASYNC_H */
