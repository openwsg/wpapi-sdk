/* OpenWSG M1 Reference & Unified Bypass Processor (DESIGN.md §01, §03, §05, §06, §07, §11).
 *
 * Pure C11, zero heap allocations and zero locks inside RT audio callbacks.
 * Demonstrates and verifies the converged OpenWSG rule:
 *   "Compute service unavailable -> SDK auto-bypasses."
 *
 *   - Plugin kernel implements ONLY normal DSP (gain / polarity inversion) and async
 *     job submit/poll via SDK `native/wsg_async.h`; zero plugin-side fallback DSP,
 *     zero private wet_tag/wet_gen validity shadow logic, zero recovery state machine.
 *   - SDK `native/wsg_async.h` (`sf_async_compute_valid` / `sf_async_range_valid`)
 *     owns interval `[apply_start, apply_end)` and 4-generation result validity.
 *   - SDK `native/wsg_bypass.h` owns the single dry alignment line (D = 0 or D = 192),
 *     mute priority, stereo-linked channel sync, sidechain exclusion, and the unified
 *     soft-bypass / service-unavailable auto-bypass branch.
 *   - Fault-injection switches exist ONLY for mandatory negative counterexample tests.
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "native/wsg_async.h"
#include "native/wsg_bypass.h"
#include "native/wsg_latency.h"

#define SF_FIXED_SAMPLE_RATE     48000u
#define SF_MAX_DELAY_D           192u
#define SF_FIXED_HOP_H           64u
#define SF_DRY_RING_FRAMES       1024u
#define SF_FAULT_RING_FRAMES     1024u
#define SF_FAULT_RING_MASK       (SF_FAULT_RING_FRAMES - 1u)
#define SF_ASYNC_QUEUE_CAP       32u
#define SF_SIM_SERVICE_SAMPLES   16u
#define SF_LATE_ONE_BLOCK_SHIFT  8u
#define SF_COEFF_MAX_HOP_AGE     2u

typedef enum SfComputeMode {
    SF_MODE_WAVEFORM = 0, /* Mode B: sample-interval async waveform hops (D = 0 or D = 192) */
    SF_MODE_COEFF    = 1  /* Mode A: async coefficient hops (D = 0, SF_DATA_CONTROL max_age) */
} SfComputeMode;

typedef enum SfServiceState {
    SERVICE_OK           = 0,
    SERVICE_TIMEOUT_1HOP = 1,
    SERVICE_EXIT         = 2
} SfServiceState;

typedef enum SfFaultMode {
    FAULT_NONE              = 0,
    FAULT_SHIFT_MINUS_1     = 1,
    FAULT_SHIFT_PLUS_1      = 2,
    FAULT_ACCEPT_STALE_GEN  = 3,
    FAULT_REPLAY_LATE_BLOCK = 4,
    FAULT_UNLINKED_STEREO   = 5,
    FAULT_ALWAYS_DRY        = 6
} SfFaultMode;

typedef enum SfScheduleAction {
    ACT_NONE                 = 0,
    ACT_SERVICE_OK           = 1,
    ACT_SERVICE_TIMEOUT_1HOP = 2,
    ACT_SERVICE_EXIT         = 3,
    ACT_SERVICE_RECONNECT    = 4,
    ACT_INJECT_STALE_GEN     = 5,
    ACT_INJECT_LATE_1BLOCK   = 6,
    ACT_DROP_RIGHT_CHANNEL   = 7
} SfScheduleAction;

typedef enum SfLoopSlotState {
    SF_SLOT_FREE      = 0,
    SF_SLOT_SUBMITTED = 1,
    SF_SLOT_DELIVERED = 2,
    SF_SLOT_ORPHANED  = 3
} SfLoopSlotState;

typedef struct SfAsyncLoopJob {
    SfLoopSlotState state;
    SfAsyncTicket ticket;
    uint32_t has_ticket;
    uint64_t seq;
    uint64_t history_gen;
    uint64_t model_gen;
    uint64_t first_sample;
    uint64_t apply_start;
    uint64_t ready_sample;
    uint32_t frames;
    uint32_t channels;
    uint32_t is_late_injected;
    uint32_t is_stale_injected;
    uint32_t has_nonfinite;
    float coeff_gain;
    float out_samples[WSG_BYPASS_MAX_MAIN_CHANNELS][SF_FIXED_HOP_H];
} SfAsyncLoopJob;

typedef struct SfUnifiedRefProc {
    WsgDelayConfig delay_cfg;
    WsgDelayPlan delay_plan;
    WsgBypassLine bypass_line;
    float dry_ring_storage[WSG_BYPASS_MAX_MAIN_CHANNELS * SF_DRY_RING_FRAMES];

    /* Production SDK lifetime and async queue (`native/wsg_async.h`). */
    SfResourceLifetime async_life;
    SfAsyncQueue async_q;
    SfAsyncOutcome last_async_outcome;

    uint32_t sample_rate;
    uint32_t declared_delay;
    uint32_t main_channels;
    uint32_t side_channels;
    SfComputeMode compute_mode;
    float wet_gain;
    int32_t dlay;
    int32_t through_delay;

    uint64_t next_seq;
    uint32_t session_gen;
    uint32_t user_bypass;
    uint32_t muted;
    SfServiceState service_state;
    SfFaultMode fault_mode;
    uint32_t inject_late_1block_pending;
    uint32_t drop_right_channel_pending;

    /* Single active committed hop payload for `[async_q.last_apply_start, async_q.last_apply_end)`. */
    float committed_wave[WSG_BYPASS_MAX_MAIN_CHANNELS][SF_FIXED_HOP_H];
    uint32_t committed_frames;

    /* Fault-only override ring used exclusively when FAULT_ACCEPT_STALE_GEN or FAULT_REPLAY_LATE_BLOCK is active. */
    float fault_ring[WSG_BYPASS_MAX_MAIN_CHANNELS][SF_FAULT_RING_FRAMES];
    uint64_t fault_tag[WSG_BYPASS_MAX_MAIN_CHANNELS][SF_FAULT_RING_FRAMES];

    /* Mode A: latest accepted async coefficient value (validity comes from sf_async_compute_valid). */
    float active_coeff_gain;

    /* Hop accumulator for H = 64 sample async submissions (main channels only). */
    float hop_accum[WSG_BYPASS_MAX_MAIN_CHANNELS][SF_FIXED_HOP_H];
    uint32_t hop_fill;
    uint64_t hop_first_sample;

    /* Simulated async device completion buffers paired with SfAsyncTicket. */
    SfAsyncLoopJob queue[SF_ASYNC_QUEUE_CAP];

    /* Runtime telemetry counters. */
    uint64_t callbacks;
    uint64_t jobs_submitted;
    uint64_t jobs_accepted;
    uint64_t stale_rejected;
    uint64_t late_rejected;
    uint64_t nonfinite_rejected;
    uint64_t service_offline_skips;
    uint64_t queue_full_drops;
    uint64_t orphaned_on_exit;
} SfUnifiedRefProc;

static inline uint32_t sf_effective_delay(const SfUnifiedRefProc *st) {
    if (st->fault_mode == FAULT_SHIFT_MINUS_1 && st->declared_delay > 0u) {
        return st->declared_delay - 1u;
    }
    if (st->fault_mode == FAULT_SHIFT_PLUS_1) {
        return st->declared_delay + 1u;
    }
    return st->declared_delay;
}

static int sf_ref_setup_async_session(SfUnifiedRefProc *st, uint32_t session_id) {
    const SfDataClass cls = (st->compute_mode == SF_MODE_COEFF) ? SF_DATA_CONTROL : SF_DATA_WAVEFORM;
    const uint64_t max_age = (uint64_t)(SF_COEFF_MAX_HOP_AGE * SF_FIXED_HOP_H);
    sf_life_init(&st->async_life, 1u, 1u, 1u, 1u);
    st->async_life.binding_gen = (uint64_t)session_id;
    st->async_life.model_gen = (uint64_t)session_id;
    st->async_life.history_gen = (uint64_t)session_id;
    if (!sf_life_prepare(&st->async_life) || !sf_life_activate(&st->async_life)) {
        return 0;
    }
    if (!sf_async_init(&st->async_q, cls, SF_ASYNC_MAX_SLOTS, max_age, 1.0, 0.0)) {
        return 0;
    }
    st->last_async_outcome = SF_ASYNC_NONE;
    st->next_seq = 0u;
    st->committed_frames = 0u;
    return 1;
}

static int sf_ref_init(SfUnifiedRefProc *st,
                       uint32_t declared_delay,
                       uint32_t main_channels,
                       uint32_t side_channels,
                       SfComputeMode compute_mode,
                       float wet_gain,
                       SfFaultMode fault_mode) {
    uint32_t eff_d;
    if (!st || (declared_delay != 0u && declared_delay != SF_MAX_DELAY_D)) return 0;
    if (main_channels == 0u || main_channels > WSG_BYPASS_MAX_MAIN_CHANNELS || side_channels > 1u) return 0;
    if (compute_mode == SF_MODE_COEFF && declared_delay != 0u) return 0;

    memset(st, 0, sizeof(*st));
    st->declared_delay = declared_delay;
    st->main_channels = main_channels;
    st->side_channels = side_channels;
    st->compute_mode = compute_mode;
    st->wet_gain = wet_gain;
    st->fault_mode = fault_mode;

    st->delay_cfg.component = 1u;
    st->delay_cfg.route = 0u;
    st->delay_cfg.rate = SF_FIXED_SAMPLE_RATE;
    st->delay_cfg.main_inputs = main_channels;
    st->delay_cfg.side_inputs = side_channels;
    st->delay_cfg.outputs = main_channels;
    st->delay_cfg.entry = "sf_ref_process";

    if (!wsg_make_delay_plan((double)declared_delay, &st->delay_plan)) {
        return 0;
    }
    st->sample_rate = SF_FIXED_SAMPLE_RATE;
    st->dlay = st->delay_plan.reported;
    st->through_delay = st->delay_plan.reported;

    eff_d = sf_effective_delay(st);
    if (!wsg_bypass_line_init(
            &st->bypass_line,
            main_channels,
            eff_d,
            (eff_d > 0u) ? st->dry_ring_storage : NULL,
            (eff_d > 0u) ? SF_DRY_RING_FRAMES : 0u)) {
        return 0;
    }

    st->session_gen = 1u;
    st->service_state = SERVICE_OK;
    st->active_coeff_gain = 1.0f;
    return sf_ref_setup_async_session(st, st->session_gen);
}

static void sf_ref_service_exit(SfUnifiedRefProc *st) {
    uint32_t i;
    const uint32_t prev_q = st->async_q.quarantined;
    st->service_state = SERVICE_EXIT;
    sf_async_on_device_lost(&st->async_q, &st->async_life);
    st->orphaned_on_exit += (uint64_t)(st->async_q.quarantined - prev_q);
    for (i = 0u; i < SF_ASYNC_QUEUE_CAP; ++i) {
        if (st->queue[i].state == SF_SLOT_SUBMITTED) {
            st->queue[i].state = SF_SLOT_ORPHANED;
        } else if (st->queue[i].state == SF_SLOT_DELIVERED) {
            st->queue[i].state = SF_SLOT_FREE;
        }
    }
}

static void sf_ref_service_enable(SfUnifiedRefProc *st) {
    uint32_t i;
    ++st->session_gen;
    if (st->session_gen == 0u) ++st->session_gen;
    st->service_state = SERVICE_OK;
    for (i = 0u; i < SF_ASYNC_QUEUE_CAP; ++i) {
        st->queue[i].state = SF_SLOT_FREE;
    }
    (void)sf_ref_setup_async_session(st, st->session_gen);
}

static void sf_ref_inject_stale_reply(SfUnifiedRefProc *st, uint64_t block_start) {
    uint32_t c, k;
    const uint32_t eff_d = sf_effective_delay(st);
    const uint64_t target_apply = (block_start >= (uint64_t)eff_d) ? block_start : (uint64_t)eff_d;
    const uint64_t stale_gen = (st->session_gen > 1u) ? (uint64_t)(st->session_gen - 1u) : 0x7FFFFFFFu;
    SfAsyncTicket forged;
    SfAsyncOutcome out;

    memset(&forged, 0, sizeof(forged));
    forged.slot = 0u;
    forged.slot_gen = 0x0FFFFFFEu;
    forged.seq = 999999u;
    forged.instance_id = st->async_life.instance_gen;
    forged.token = 0xDEADBEEFCAFEBABEULL;

    out = sf_async_deliver_ticket_ex(&st->async_q, &st->async_life, forged, stale_gen, 1, 0.421875, 0.0, 1);
    if (out != SF_ASYNC_ACCEPTED) {
        if (st->fault_mode == FAULT_ACCEPT_STALE_GEN) {
            for (c = 0u; c < st->main_channels; ++c) {
                for (k = 0u; k < SF_FIXED_HOP_H; ++k) {
                    const uint64_t out_n = target_apply + (uint64_t)k;
                    const uint32_t idx = (uint32_t)(out_n & (uint64_t)SF_FAULT_RING_MASK);
                    st->fault_ring[c][idx] = 0.421875f + (float)k * 0.00390625f;
                    st->fault_tag[c][idx] = out_n + 1u;
                }
            }
            ++st->jobs_accepted;
        } else {
            ++st->stale_rejected;
        }
    }
}

static void sf_ref_apply_action(SfUnifiedRefProc *st, SfScheduleAction action, uint64_t block_start) {
    if (!st) return;
    switch (action) {
        case ACT_NONE:
            break;
        case ACT_SERVICE_OK:
            st->service_state = SERVICE_OK;
            break;
        case ACT_SERVICE_TIMEOUT_1HOP:
            st->service_state = SERVICE_TIMEOUT_1HOP;
            break;
        case ACT_SERVICE_EXIT:
            sf_ref_service_exit(st);
            break;
        case ACT_SERVICE_RECONNECT:
            sf_ref_service_enable(st);
            break;
        case ACT_INJECT_STALE_GEN:
            sf_ref_inject_stale_reply(st, block_start);
            break;
        case ACT_INJECT_LATE_1BLOCK:
            st->inject_late_1block_pending = 1u;
            break;
        case ACT_DROP_RIGHT_CHANNEL:
            st->drop_right_channel_pending = 1u;
            break;
        default:
            break;
    }
}

static void sf_ref_submit_hop(SfUnifiedRefProc *st,
                              uint64_t first_sample,
                              uint64_t post_sample,
                              uint32_t hop_frames) {
    uint32_t free_idx = SF_ASYNC_QUEUE_CAP;
    uint32_t i, c, k;
    uint32_t eff_d;
    uint64_t apply_start, apply_end, deadline_sample;
    SfTaskIdentity id;
    SfAsyncTicket tk;
    SfAsyncOutcome sub_out;
    SfAsyncLoopJob *job;
    float eff_gain;
    float nan_val = 0.0f;
    const uint32_t nan_bits = 0x7FC00000u;
    memcpy(&nan_val, &nan_bits, sizeof(float));

    if (st->service_state == SERVICE_EXIT) {
        ++st->service_offline_skips;
        return;
    }

    eff_d = sf_effective_delay(st);
    apply_start = first_sample + (uint64_t)eff_d;
    apply_end = apply_start + (uint64_t)hop_frames;
    deadline_sample = (st->compute_mode == SF_MODE_COEFF)
                          ? (first_sample + (uint64_t)hop_frames + st->async_q.max_age_samples)
                          : apply_start;
    const uint64_t prev_seq = st->next_seq;
    if (!++st->next_seq) ++st->next_seq;
    const uint64_t seq = st->next_seq;
    if (st->compute_mode == SF_MODE_COEFF) {
        id = sf_life_make_id(
            &st->async_life,
            seq,
            prev_seq,
            first_sample,
            hop_frames,
            deadline_sample
        );
    } else {
        id = sf_life_make_id_ex(
            &st->async_life,
            seq,
            prev_seq,
            first_sample,
            hop_frames,
            deadline_sample,
            apply_start,
            apply_end
        );
    }
    sub_out = sf_async_submit_ticket(&st->async_q, &st->async_life, id, &tk);
    if (sub_out != SF_ASYNC_ACCEPTED) {
        ++st->queue_full_drops;
        return;
    }
    ++st->jobs_submitted;

    if (st->compute_mode == SF_MODE_COEFF && st->service_state == SERVICE_TIMEOUT_1HOP) {
        /* Mode A timeout: ticket submitted to SfAsyncQueue, worker stalls without delivering reply. */
        return;
    }

    for (i = 0u; i < SF_ASYNC_QUEUE_CAP; ++i) {
        if (st->queue[i].state == SF_SLOT_FREE) {
            free_idx = i;
            break;
        }
    }
    if (free_idx == SF_ASYNC_QUEUE_CAP) {
        ++st->queue_full_drops;
        return;
    }

    eff_gain = (st->fault_mode == FAULT_ALWAYS_DRY) ? 1.0f : st->wet_gain;
    job = &st->queue[free_idx];
    memset(job, 0, sizeof(*job));
    job->state = SF_SLOT_SUBMITTED;
    job->ticket = tk;
    job->has_ticket = 1u;
    job->seq = seq;
    job->history_gen = id.history_gen;
    job->model_gen = id.model_gen;
    job->first_sample = first_sample;
    job->apply_start = apply_start;
    job->frames = hop_frames;
    job->channels = st->main_channels;
    job->coeff_gain = eff_gain;

    for (c = 0u; c < st->main_channels; ++c) {
        const int poison_ch1 = (c == 1u && st->drop_right_channel_pending != 0u);
        if (poison_ch1) job->has_nonfinite = 1u;
        for (k = 0u; k < hop_frames; ++k) {
            job->out_samples[c][k] = poison_ch1 ? nan_val : (eff_gain * st->hop_accum[c][k]);
        }
    }
    st->drop_right_channel_pending = 0u;

    if (st->inject_late_1block_pending) {
        job->ready_sample = apply_start + (uint64_t)SF_LATE_ONE_BLOCK_SHIFT;
        job->is_late_injected = 1u;
        st->inject_late_1block_pending = 0u;
    } else if (st->service_state == SERVICE_TIMEOUT_1HOP) {
        job->ready_sample = apply_start + (uint64_t)hop_frames;
    } else if (eff_d == 0u && st->compute_mode == SF_MODE_WAVEFORM) {
        job->ready_sample = first_sample;
    } else {
        job->ready_sample = post_sample + (uint64_t)SF_SIM_SERVICE_SAMPLES;
    }
}

/* Deliver completed simulated worker jobs into SfAsyncQueue at callback boundary `deliver_cutoff`. */
static void sf_ref_deliver_ready(SfUnifiedRefProc *st, uint64_t deliver_cutoff) {
    uint32_t i, c, k;
    if (st->service_state == SERVICE_EXIT) {
        return;
    }
    for (i = 0u; i < SF_ASYNC_QUEUE_CAP; ++i) {
        SfAsyncLoopJob *job = &st->queue[i];
        SfAsyncOutcome dlv;
        int coeff_finite;
        if (job->state != SF_SLOT_SUBMITTED || deliver_cutoff < job->ready_sample) {
            continue;
        }
        coeff_finite = wsg_bypass_float_is_finite(job->coeff_gain);
        if (!coeff_finite || (job->has_nonfinite && st->fault_mode != FAULT_UNLINKED_STEREO)) {
            ++st->nonfinite_rejected;
        }
        dlv = sf_async_deliver_ticket_ex(
            &st->async_q,
            &st->async_life,
            job->ticket,
            job->history_gen,
            1,
            (double)job->coeff_gain,
            (double)job->seq,
            coeff_finite
        );
        if (st->compute_mode == SF_MODE_WAVEFORM && deliver_cutoff > job->apply_start) {
            if (st->fault_mode == FAULT_REPLAY_LATE_BLOCK && job->is_late_injected) {
                for (c = 0u; c < job->channels; ++c) {
                    for (k = 0u; k < job->frames; ++k) {
                        const uint64_t out_n = deliver_cutoff + (uint64_t)k;
                        const uint32_t idx = (uint32_t)(out_n & (uint64_t)SF_FAULT_RING_MASK);
                        st->fault_ring[c][idx] = job->out_samples[c][k];
                        st->fault_tag[c][idx] = out_n + 1u;
                    }
                }
                ++st->jobs_accepted;
            } else {
                ++st->late_rejected;
            }
            if (dlv != SF_ASYNC_ACCEPTED) {
                job->state = SF_SLOT_FREE;
                continue;
            }
        }
        if (dlv == SF_ASYNC_ACCEPTED) {
            job->state = SF_SLOT_DELIVERED;
        } else {
            if (job->history_gen != st->async_life.history_gen || job->model_gen != st->async_life.model_gen) {
                ++st->stale_rejected;
            }
            job->state = SF_SLOT_FREE;
        }
    }
}

/* Poll SfAsyncQueue at sample `poll_sample` and copy any newly accepted payload into active state. */
static void sf_ref_poll_at(SfUnifiedRefProc *st, uint64_t poll_sample) {
    uint64_t accepted_seq = 0u;
    uint32_t i, c, k;
    st->last_async_outcome = sf_async_poll_and_consume(
        &st->async_q, &st->async_life, SF_ASYNC_MAX_SLOTS, poll_sample, &accepted_seq
    );
    if (accepted_seq == 0u) {
        return;
    }
    for (i = 0u; i < SF_ASYNC_QUEUE_CAP; ++i) {
        SfAsyncLoopJob *job = &st->queue[i];
        if (job->state == SF_SLOT_DELIVERED && job->seq == accepted_seq) {
            if (st->compute_mode == SF_MODE_COEFF) {
                st->active_coeff_gain = job->coeff_gain;
            } else {
                for (c = 0u; c < job->channels; ++c) {
                    for (k = 0u; k < job->frames; ++k) {
                        st->committed_wave[c][k] = job->out_samples[c][k];
                    }
                }
                st->committed_frames = job->frames;
            }
            ++st->jobs_accepted;
            job->state = SF_SLOT_FREE;
        } else if (job->state == SF_SLOT_DELIVERED && sf_async_seq_after(accepted_seq, job->seq)) {
            job->state = SF_SLOT_FREE;
        }
    }
}

/* RT audio callback: interleaved input [main_0 .. main_{M-1}, side_0 ..] -> interleaved output [main_0 .. main_{M-1}].
 * Uses ONLY production `sf_async_compute_valid()` + `wsg_bypass_line_step()`. */
static void sf_ref_process(SfUnifiedRefProc *st,
                           const float *in_interleaved,
                           float *out_interleaved,
                           uint32_t frames) {
    uint32_t i, c;
    uint32_t in_stride, out_stride, hop_target;
    uint64_t block_start, block_end;

    if (!st || !in_interleaved || !out_interleaved || frames == 0u) return;

    in_stride = st->main_channels + st->side_channels;
    out_stride = st->main_channels;
    block_start = st->bypass_line.cursor;
    block_end = block_start + (uint64_t)frames;
    hop_target = (st->declared_delay == 0u && st->compute_mode == SF_MODE_WAVEFORM) ? 1u : SF_FIXED_HOP_H;

    sf_ref_deliver_ready(st, block_start);

    for (i = 0u; i < frames; ++i) {
        const uint64_t n = st->bypass_line.cursor;
        const float *frame_in = in_interleaved + (size_t)i * (size_t)in_stride;
        float *frame_out = out_interleaved + (size_t)i * (size_t)out_stride;
        float main_x[WSG_BYPASS_MAX_MAIN_CHANNELS];
        float wet_y[WSG_BYPASS_MAX_MAIN_CHANNELS];
        int compute_valid = 0;

        for (c = 0u; c < st->main_channels; ++c) {
            main_x[c] = frame_in[c];
        }

        if (st->hop_fill == 0u) {
            st->hop_first_sample = n;
        }
        for (c = 0u; c < st->main_channels; ++c) {
            st->hop_accum[c][st->hop_fill] = main_x[c];
        }
        ++st->hop_fill;
        if (st->hop_fill == hop_target) {
            sf_ref_submit_hop(st, st->hop_first_sample, block_end, hop_target);
            st->hop_fill = 0u;
            if (hop_target == 1u) {
                sf_ref_deliver_ready(st, n);
            }
        }

        sf_ref_poll_at(st, n);
        compute_valid = sf_async_compute_valid(&st->async_q, &st->async_life, st->last_async_outcome);

        if (st->compute_mode == SF_MODE_COEFF) {
            for (c = 0u; c < st->main_channels; ++c) {
                wet_y[c] = st->active_coeff_gain * main_x[c];
            }
        } else {
            if (compute_valid) {
                const uint64_t off = n - st->async_q.last_apply_start;
                if (off < (uint64_t)st->committed_frames) {
                    for (c = 0u; c < st->main_channels; ++c) {
                        wet_y[c] = st->committed_wave[c][(uint32_t)off];
                    }
                } else {
                    compute_valid = 0;
                    for (c = 0u; c < st->main_channels; ++c) wet_y[c] = 0.0f;
                }
            } else {
                for (c = 0u; c < st->main_channels; ++c) wet_y[c] = 0.0f;
            }

            /* Fault-only override for negative counterexamples 3 & 4. */
            if (st->fault_mode == FAULT_ACCEPT_STALE_GEN || st->fault_mode == FAULT_REPLAY_LATE_BLOCK) {
                const uint32_t fidx = (uint32_t)(n & (uint64_t)SF_FAULT_RING_MASK);
                int has_fault_sample = 1;
                for (c = 0u; c < st->main_channels; ++c) {
                    if (st->fault_tag[c][fidx] != (n + 1u)) {
                        has_fault_sample = 0;
                    }
                }
                if (has_fault_sample) {
                    for (c = 0u; c < st->main_channels; ++c) {
                        wet_y[c] = st->fault_ring[c][fidx];
                        st->fault_tag[c][fidx] = 0u;
                    }
                    compute_valid = 1;
                }
            }

            /* Negative counterexample fault 5: deliberately bypass channels independently instead of SDK stereo link. */
            if (st->fault_mode == FAULT_UNLINKED_STEREO && st->main_channels == 2u &&
                !st->muted && !st->user_bypass && n >= (uint64_t)sf_effective_delay(st)) {
                float dummy_out[WSG_BYPASS_MAX_MAIN_CHANNELS];
                wsg_bypass_line_step(&st->bypass_line, main_x, 0, 1, 0, NULL, dummy_out);
                for (c = 0u; c < 2u; ++c) {
                    frame_out[c] = (compute_valid && wsg_bypass_float_is_finite(wet_y[c])) ? wet_y[c] : dummy_out[c];
                }
                continue;
            }
        }

        /* Single authoritative SDK unified output selection. */
        wsg_bypass_line_step(
            &st->bypass_line,
            main_x,
            (int)st->muted,
            (int)st->user_bypass,
            compute_valid,
            wet_y,
            frame_out
        );
    }

    ++st->callbacks;
}

#ifndef SF_FIXED_LATENCY_REF_NO_MAIN

#include <stdio.h>
#include <stdlib.h>

#ifdef SF_WRAP_ALLOC_PROOF
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void  __real_free(void *ptr);

static volatile int g_sf_in_rt = 0;
static volatile uint64_t g_sf_rt_allocs = 0u;
static volatile uint64_t g_sf_rt_frees = 0u;
static volatile uint64_t g_sf_nonrt_allocs = 0u;
static volatile uint64_t g_sf_nonrt_frees = 0u;

void *__wrap_malloc(size_t size) {
    if (g_sf_in_rt) ++g_sf_rt_allocs;
    else ++g_sf_nonrt_allocs;
    return __real_malloc(size);
}

void *__wrap_calloc(size_t nmemb, size_t size) {
    if (g_sf_in_rt) ++g_sf_rt_allocs;
    else ++g_sf_nonrt_allocs;
    return __real_calloc(nmemb, size);
}

void *__wrap_realloc(void *ptr, size_t size) {
    if (g_sf_in_rt) ++g_sf_rt_allocs;
    else ++g_sf_nonrt_allocs;
    return __real_realloc(ptr, size);
}

void __wrap_free(void *ptr) {
    if (ptr) {
        if (g_sf_in_rt) ++g_sf_rt_frees;
        else ++g_sf_nonrt_frees;
    }
    __real_free(ptr);
}
#endif

typedef struct SfScheduleStep {
    uint32_t frames;
    uint32_t bypass;
    uint32_t muted;
    uint32_t action;
} SfScheduleStep;

static uint32_t sf_fnv1a_bytes(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint32_t)p[i];
        h *= 16777619u;
    }
    return h;
}

static int sf_load_schedule(const char *path, SfScheduleStep **out_steps, size_t *out_count, uint64_t *out_total_frames) {
    FILE *fp = fopen(path, "r");
    size_t cap = 256u;
    size_t count = 0u;
    uint64_t total = 0u;
    SfScheduleStep *steps;
    char line[256];

    if (!fp) return 0;
    steps = (SfScheduleStep *)malloc(cap * sizeof(SfScheduleStep));
    if (!steps) {
        fclose(fp);
        return 0;
    }

    while (fgets(line, (int)sizeof(line), fp)) {
        unsigned frames = 0u, bypass = 0u, muted = 0u, action = 0u;
        const int parsed = sscanf(line, "%u %u %u %u", &frames, &bypass, &muted, &action);
        if (parsed == 3) {
            action = muted;
            muted = 0u;
        } else if (parsed != 4) {
            continue;
        }
        if (frames == 0u) {
            free(steps);
            fclose(fp);
            return 0;
        }
        if (count == cap) {
            SfScheduleStep *grown;
            cap *= 2u;
            grown = (SfScheduleStep *)realloc(steps, cap * sizeof(SfScheduleStep));
            if (!grown) {
                free(steps);
                fclose(fp);
                return 0;
            }
            steps = grown;
        }
        steps[count].frames = (uint32_t)frames;
        steps[count].bypass = (uint32_t)bypass;
        steps[count].muted = (uint32_t)muted;
        steps[count].action = (uint32_t)action;
        total += (uint64_t)frames;
        ++count;
    }
    fclose(fp);
    if (count == 0u) {
        free(steps);
        return 0;
    }
    *out_steps = steps;
    *out_count = count;
    *out_total_frames = total;
    return 1;
}

int main(int argc, char **argv) {
    const char *in_path = NULL;
    const char *out_path = NULL;
    const char *sched_path = NULL;
    const char *report_path = NULL;
    int fault_int = 0;
    int delay_int = 192;
    int channels_int = 1;
    int side_int = 0;
    int mode_int = 0;
    float wet_gain = 1.0f;
    int i;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) {
            in_path = argv[++i];
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--schedule") == 0 && i + 1 < argc) {
            sched_path = argv[++i];
        } else if (strcmp(argv[i], "--fault") == 0 && i + 1 < argc) {
            fault_int = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--delay") == 0 && i + 1 < argc) {
            delay_int = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--channels") == 0 && i + 1 < argc) {
            channels_int = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--side") == 0 && i + 1 < argc) {
            side_int = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            mode_int = (strcmp(m, "coeff") == 0) ? (int)SF_MODE_COEFF : (int)SF_MODE_WAVEFORM;
        } else if (strcmp(argv[i], "--wet-gain") == 0 && i + 1 < argc) {
            wet_gain = (float)atof(argv[++i]);
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            report_path = argv[++i];
        } else {
            fprintf(stderr, "Unknown or incomplete argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (!in_path || !out_path || !sched_path || fault_int < 0 || fault_int > 6 ||
        (delay_int != 0 && delay_int != 192) || (channels_int != 1 && channels_int != 2) ||
        (side_int != 0 && side_int != 1)) {
        fprintf(stderr, "Invalid CLI arguments\n");
        return 2;
    }

    {
        void *volatile wrap_probe = malloc(16u);
        if (!wrap_probe) return 3;
        free(wrap_probe);
    }

    {
        SfScheduleStep *steps = NULL;
        size_t step_count = 0u;
        uint64_t total_frames = 0u;
        size_t in_stride, out_stride, in_elems, out_elems;
        const size_t guard_elems = 16u;
        float *in_buf, *out_alloc, *out_buf;
        FILE *fin, *fout;
        uint32_t in_hash_before, in_hash_after;
        const uint32_t guard_bits = 0xDEADBEEFu;
        const uint32_t nan_bits = 0x7FC00000u;
        float guard_val = 0.0f, nan_val = 0.0f;
        size_t k, s, offset_frames;
        static SfUnifiedRefProc proc;
        uint64_t rt_allocs = 0u, rt_frees = 0u;
        int wrap_hook_active = 0, input_guard_ok = 0, output_guard_ok = 1;
        char json_buf[2560];
        int json_len;

        if (!sf_load_schedule(sched_path, &steps, &step_count, &total_frames)) {
            fprintf(stderr, "Failed to load schedule: %s\n", sched_path);
            return 4;
        }

        in_stride = (size_t)(channels_int + side_int);
        out_stride = (size_t)channels_int;
        in_elems = (size_t)total_frames * in_stride;
        out_elems = (size_t)total_frames * out_stride;

        in_buf = (float *)malloc(in_elems * sizeof(float));
        out_alloc = (float *)malloc((out_elems + 2u * guard_elems) * sizeof(float));
        if (!in_buf || !out_alloc) {
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 5;
        }

        fin = fopen(in_path, "rb");
        if (!fin) {
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 6;
        }
        if (fread(in_buf, sizeof(float), in_elems, fin) != in_elems) {
            fclose(fin);
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 7;
        }
        fclose(fin);

        in_hash_before = sf_fnv1a_bytes(in_buf, in_elems * sizeof(float));
        memcpy(&guard_val, &guard_bits, sizeof(float));
        memcpy(&nan_val, &nan_bits, sizeof(float));
        for (k = 0u; k < guard_elems; ++k) {
            out_alloc[k] = guard_val;
            out_alloc[guard_elems + out_elems + k] = guard_val;
        }
        out_buf = out_alloc + guard_elems;
        for (k = 0u; k < out_elems; ++k) {
            out_buf[k] = nan_val;
        }

        if (!sf_ref_init(
                &proc,
                (uint32_t)delay_int,
                (uint32_t)channels_int,
                (uint32_t)side_int,
                (SfComputeMode)mode_int,
                wet_gain,
                (SfFaultMode)fault_int)) {
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 8;
        }

#ifdef SF_WRAP_ALLOC_PROOF
        g_sf_rt_allocs = 0u;
        g_sf_rt_frees = 0u;
        g_sf_in_rt = 1;
#endif

        offset_frames = 0u;
        for (s = 0u; s < step_count; ++s) {
            const SfScheduleStep stp = steps[s];
            sf_ref_apply_action(&proc, (SfScheduleAction)stp.action, proc.bypass_line.cursor);
            proc.user_bypass = stp.bypass ? 1u : 0u;
            proc.muted = stp.muted ? 1u : 0u;
            sf_ref_process(
                &proc,
                in_buf + offset_frames * in_stride,
                out_buf + offset_frames * out_stride,
                stp.frames
            );
            offset_frames += (size_t)stp.frames;
        }

#ifdef SF_WRAP_ALLOC_PROOF
        g_sf_in_rt = 0;
        rt_allocs = g_sf_rt_allocs;
        rt_frees = g_sf_rt_frees;
        wrap_hook_active = (g_sf_nonrt_allocs > 0u && g_sf_nonrt_frees > 0u) ? 1 : 0;
#endif

        in_hash_after = sf_fnv1a_bytes(in_buf, in_elems * sizeof(float));
        input_guard_ok = (in_hash_before == in_hash_after) ? 1 : 0;
        for (k = 0u; k < guard_elems; ++k) {
            uint32_t lo_bits = 0u, hi_bits = 0u;
            memcpy(&lo_bits, &out_alloc[k], sizeof(uint32_t));
            memcpy(&hi_bits, &out_alloc[guard_elems + out_elems + k], sizeof(uint32_t));
            if (lo_bits != guard_bits || hi_bits != guard_bits) {
                output_guard_ok = 0;
                break;
            }
        }

        fout = fopen(out_path, "wb");
        if (!fout) {
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 9;
        }
        if (fwrite(out_buf, sizeof(float), out_elems, fout) != out_elems) {
            fclose(fout);
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 10;
        }
        fclose(fout);

        json_len = snprintf(
            json_buf,
            sizeof(json_buf),
            "{"
            "\"sample_rate\":%u,"
            "\"declared_dlay\":%d,"
            "\"through_delay\":%d,"
            "\"plan_samples\":%.6f,"
            "\"plan_reported\":%d,"
            "\"main_channels\":%u,"
            "\"side_channels\":%u,"
            "\"compute_mode\":%d,"
            "\"wet_gain\":%.6f,"
            "\"hop_size\":%u,"
            "\"fault_mode\":%d,"
            "\"total_frames\":%llu,"
            "\"callbacks\":%llu,"
            "\"final_cursor\":%llu,"
            "\"session_gen\":%u,"
            "\"last_reason\":%d,"
            "\"status_text\":\"%s\","
            "\"jobs_submitted\":%llu,"
            "\"jobs_accepted\":%llu,"
            "\"wet_samples\":%llu,"
            "\"fallback_samples\":%llu,"
            "\"bypass_samples\":%llu,"
            "\"muted_samples\":%llu,"
            "\"prefill_samples\":%llu,"
            "\"stale_rejected\":%llu,"
            "\"late_rejected\":%llu,"
            "\"nonfinite_rejected\":%llu,"
            "\"service_offline_skips\":%llu,"
            "\"queue_full_drops\":%llu,"
            "\"orphaned_on_exit\":%llu,"
            "\"wrap_hook_active\":%d,"
            "\"rt_allocs\":%llu,"
            "\"rt_frees\":%llu,"
            "\"input_guard_ok\":%d,"
            "\"output_guard_ok\":%d"
            "}\n",
            proc.sample_rate,
            proc.dlay,
            proc.through_delay,
            proc.delay_plan.samples,
            proc.delay_plan.reported,
            proc.main_channels,
            proc.side_channels,
            (int)proc.compute_mode,
            (double)proc.wet_gain,
            (unsigned)SF_FIXED_HOP_H,
            (int)proc.fault_mode,
            (unsigned long long)total_frames,
            (unsigned long long)proc.callbacks,
            (unsigned long long)proc.bypass_line.cursor,
            proc.session_gen,
            (int)proc.bypass_line.last_reason,
            wsg_bypass_status_text(proc.bypass_line.last_reason),
            (unsigned long long)proc.jobs_submitted,
            (unsigned long long)proc.jobs_accepted,
            (unsigned long long)proc.bypass_line.wet_frames,
            (unsigned long long)proc.bypass_line.auto_bypass_frames,
            (unsigned long long)proc.bypass_line.user_bypass_frames,
            (unsigned long long)proc.bypass_line.muted_frames,
            (unsigned long long)proc.bypass_line.prefill_frames,
            (unsigned long long)proc.stale_rejected,
            (unsigned long long)proc.late_rejected,
            (unsigned long long)proc.nonfinite_rejected,
            (unsigned long long)proc.service_offline_skips,
            (unsigned long long)proc.queue_full_drops,
            (unsigned long long)proc.orphaned_on_exit,
            wrap_hook_active,
            (unsigned long long)rt_allocs,
            (unsigned long long)rt_frees,
            input_guard_ok,
            output_guard_ok
        );

        if (json_len <= 0 || (size_t)json_len >= sizeof(json_buf)) {
            free(steps);
            free(in_buf);
            free(out_alloc);
            return 11;
        }

        fputs(json_buf, stdout);
        if (report_path) {
            FILE *frep = fopen(report_path, "wb");
            if (frep) {
                fwrite(json_buf, 1u, (size_t)json_len, frep);
                fclose(frep);
            }
        }

        free(steps);
        free(in_buf);
        free(out_alloc);
    }
    return 0;
}

#endif /* SF_FIXED_LATENCY_REF_NO_MAIN */
