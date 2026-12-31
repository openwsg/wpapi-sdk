#ifndef __linux__
#error "StreamOffload DSP requires a Linux SoundGrid Server"
#endif
#include "native/wsg_process.h"
#include "native/wsg_compute_abi.h"
#include "native/wsg_bypass.h"
#include "native/wsg_compute_telemetry.h"
#include "native/wsg_rt_guard.h"
#include "layout.h"
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <x86intrin.h>

/* Arena discovery and page population happen strictly at DSO load time,
 * never inside the real-time audio callback. */
static WsgArena *arena;
__attribute__((constructor)) static void attach(void) {
    const char *path = getenv("OPENWSG_ACCEL_ARENA");
    if (!path || !*path) path = WSG_DEFAULT_ARENA_PATH;
    int fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    if (lseek(fd, 0, SEEK_END) == (off_t)sizeof(WsgArena)) {
        void *p = mmap(NULL, sizeof(WsgArena), PROT_READ | PROT_WRITE,
                       MAP_SHARED | MAP_POPULATE, fd, 0);
        if (p != MAP_FAILED) arena = (WsgArena *)p;
    }
    close(fd);
}
__attribute__((destructor)) static void detach(void) {
    if (arena) munmap(arena, sizeof(WsgArena));
}

enum {
    RFS_H = 192, RFS_D = 512, RFS_L = 16, RFS_K = 64,
    RFS_F_MAX = (RFS_D - RFS_H - RFS_L - RFS_K + 1) / 2,
    SUB_OK = 0, SUB_NO_ACCELD = 2, SUB_NO_QUOTA = 3, SUB_FLAP_LOCKED = 4, SUB_PAUSED = 5
};

typedef struct {
    uint64_t generation;
    uint32_t index, rejected;
} Lane;

typedef struct {
    WsgBypassLine line;
    WsgFaultController fault;
    uintptr_t owner;
    Lane lane[2];
    uint64_t session, beat_ns, beat_frame, stream_base, host_base, cursor;
    uint32_t channels, rate, coef_epoch, connected, armed;
    uint32_t cached, subcode, peak_cycles, auto_blocks, fault_events;
} Stream;

typedef struct {
    float wet[2][RFS_F_MAX + RFS_K];
    unsigned pre, valid;
    int ready;
} Block;

_Static_assert(sizeof(Stream) <= sizeof(((ProjectHistory *)0)->control), "control words");
_Static_assert(RFS_D == PROJECT_LATENCY && RFS_K == 64 && RFS_F_MAX == 120, "timing");
_Static_assert(sizeof(ProjectHistory) == 2338 * sizeof(uint32_t), "ProcessXML States");

static inline uint64_t lane_epoch(const Stream *s, unsigned c) {
    return ((((uint64_t)s->owner >> 2) & 0x0000FFFFFFFFFFFFULL) << 2) |
           ((uint64_t)(s->coef_epoch & 0x3FFFu) << 50) | (uint64_t)(c + 1u);
}

static void release_slots(Stream *s) {
    if (!arena || !wsg_compatible(&arena->header)) return;
    for (unsigned c = 0; c < s->channels; ++c) {
        Lane *l = &s->lane[c];
        if (!l->generation || l->index >= WSG_SLOTS) continue;
        uint64_t ep = lane_epoch(s, c);
        WsgSlot *slot = &arena->slots[l->index];
        if (wsg_matches(arena, &slot->ctrl, s->session, ep) &&
            !wsg_gate_cas(&slot->ctrl, wsg_gate(l->generation, WSG_REQUESTED),
                          wsg_gate(l->generation, WSG_REVOKING)) &&
            wsg_enter(arena, (int)l->index, s->session, l->generation, ep)) {
            (void)wsg_revoke(&slot->ctrl);
            wsg_leave(slot);
        }
        l->generation = 0;
        l->rejected = 0;
    }
}

static void exchange_stream(Stream *s, Block *b, WsgSlot **slots,
                            const WsgAudioBuffer *in, unsigned n, uint64_t now_ns) {
    const unsigned nc = s->channels;
    uint64_t wr = wsg_load(&slots[0]->stream.in_cursor);
    uint64_t ready = wr;
    for (unsigned c = 0; c < nc; ++c) {
        WsgStream *st = &slots[c]->stream;
        uint64_t done = wsg_load(&st->consumed_cursor);
        uint64_t wet = wsg_load(&st->wet_cursor);
        if (wsg_load(&st->in_cursor) != wr || wr < done || wr - done > WSG_RING - n ||
            wet > wr) {
            s->connected = 0;
            s->subcode = SUB_NO_ACCELD;
            return;
        }
        if (wet < ready) ready = wet;
    }
    if (!s->connected) {
        s->host_base = s->cursor;
        s->stream_base = wr;
        for (unsigned c = 0; c < nc; ++c)
            wsg_store(&slots[c]->stream.read_cursor, wr);
        s->connected = 1;
    }
    uint64_t hop_budget_ns = ((uint64_t)(RFS_D - RFS_K) * 1000000000ULL) / s->rate;
    for (unsigned c = 0; c < nc; ++c) {
        WsgStream *st = &slots[c]->stream;
        for (unsigned i = 0; i < n; ++i) {
            uint64_t pos = wr + i;
            st->in_ring[pos % WSG_RING] = wsg_sanitize_float(wsg_load_sample(in + c, i));
            if ((pos % RFS_H) == 0)
                st->hop_deadlines[(pos / RFS_H) % 16] = now_ns + hop_budget_ns;
        }
        st->deadline_ns = now_ns + hop_budget_ns;
        wsg_store(&st->in_cursor, wr + n);
    }
    uint64_t elapsed = s->cursor - s->host_base;
    b->pre = elapsed < RFS_D ? (unsigned)(RFS_D - elapsed) : 0;
    if (b->pre >= n) {
        b->pre = n;
        s->subcode = SUB_OK;
        return;
    }
    uint64_t src = s->stream_base + elapsed + b->pre - RFS_D;
    unsigned needed = n - b->pre + RFS_K;
    uint64_t span = ready > src ? ready - src : 0;
    b->valid = span > WSG_RING ? 0 : span < needed ? (unsigned)span : needed;
    for (unsigned c = 0; c < nc; ++c) {
        WsgStream *st = &slots[c]->stream;
        for (unsigned i = 0; i < b->valid; ++i) {
            float y = st->wet_ring[(src + i) % WSG_RING];
            if (!wsg_bypass_float_is_finite(y) || y < -16.f || y > 16.f) {
                b->valid = i;
                break;
            }
            b->wet[c][b->pre + i] = y;
        }
        wsg_store(&st->read_cursor, src + (n - b->pre));
    }
    b->ready = (b->valid == needed);
    s->subcode = b->ready ? SUB_OK : SUB_NO_ACCELD;
}

static void transfer(Stream *s, Block *b, const WsgAudioBuffer *in,
                     unsigned n, unsigned mode, uint64_t *out_now_ns) {
    *out_now_ns = 0;
    if (mode != 0) { s->subcode = SUB_PAUSED; }
    if (!arena || !wsg_compatible(&arena->header)) {
        s->connected = 0;
        s->subcode = mode ? SUB_PAUSED : SUB_NO_ACCELD;
        return;
    }
    uint64_t sid = wsg_load(&arena->header.session_id);
    uint64_t beat = wsg_load(&arena->header.heartbeat_mono_ns);
    if (!sid || !beat) {
        s->connected = 0;
        s->subcode = mode ? SUB_PAUSED : SUB_NO_ACCELD;
        return;
    }
    if (sid != s->session) {
        s->session = sid;
        s->connected = 0;
        for (unsigned c = 0; c < s->channels; ++c) {
            s->lane[c].generation = 0;
            s->lane[c].rejected = 0;
        }
    }
    if (beat != s->beat_ns) {
        s->beat_ns = beat;
        s->beat_frame = s->cursor;
    }
    uint64_t now_ns = beat + ((s->cursor - s->beat_frame) * 1000000000ULL) / s->rate;
    *out_now_ns = now_ns;
    if (now_ns - beat > WSG_HEALTH_NS || n > RFS_F_MAX) {
        s->connected = 0;
        s->subcode = mode ? SUB_PAUSED : SUB_NO_ACCELD;
        return;
    }

    WsgSlot *pinned[2] = {NULL, NULL};
    int all_active = 1;
    for (unsigned c = 0; c < s->channels; ++c) {
        Lane *l = &s->lane[c];
        uint64_t ep = lane_epoch(s, c);
        if (!l->generation && !l->rejected && mode == 0) {
            WsgSlotSpec spec;
            memset(&spec, 0, sizeof spec);
            spec.mode = WSG_MODE_B;
            spec.backend = WSG_CPU;
            spec.sample_rate = s->rate;
            spec.channels = 1u;
            spec.hop_frames = RFS_H;
            spec.delay_frames = RFS_D;
            for (unsigned idx = 0; idx < WSG_SLOTS; ++idx) {
                uint64_t gen = 0;
                if (wsg_claim_spec(arena, (int)idx, &spec, ep, sid, &gen)) {
                    l->index = idx;
                    l->generation = gen;
                    break;
                }
            }
        }
        if (!l->generation || !wsg_enter(arena, (int)l->index, sid, l->generation, ep)) {
            all_active = 0;
            continue;
        }
        WsgSlot *slot = &arena->slots[l->index];
        pinned[c] = slot;
        wsg_store(&slot->ctrl.lease_cursor, s->cursor + n + 1u);
        uint32_t st = wsg_state(&slot->ctrl);
        if (st == WSG_REJECTED) {
            l->rejected = slot->ctrl.reject_reason == WSG_NO_QUOTA ? SUB_NO_QUOTA : SUB_NO_ACCELD;
            (void)wsg_revoke(&slot->ctrl);
            l->generation = 0;
            all_active = 0;
            continue;
        }
        if (mode == 0 && (st == WSG_RESERVED || st == WSG_SUSPENDED)) {
            if (wsg_move(&slot->ctrl, st, WSG_ACTIVE)) st = WSG_ACTIVE;
        } else if (mode != 0 && st == WSG_ACTIVE) {
            if (wsg_move(&slot->ctrl, WSG_ACTIVE, WSG_SUSPENDED)) st = WSG_SUSPENDED;
        }
        if (st != WSG_ACTIVE || mode != 0) all_active = 0;
    }

    if (mode != 0) {
        s->connected = 0;
        s->subcode = SUB_PAUSED;
    } else if (all_active) {
        exchange_stream(s, b, pinned, in, n, now_ns);
    } else {
        s->connected = 0;
        s->subcode = (s->lane[0].rejected == SUB_NO_QUOTA ||
                      (s->channels == 2 && s->lane[1].rejected == SUB_NO_QUOTA))
                     ? SUB_NO_QUOTA : SUB_NO_ACCELD;
    }

    for (unsigned c = 0; c < s->channels; ++c) {
        if (pinned[c]) wsg_leave(pinned[c]);
    }
}

static void render(Stream *s, ProjectHistory *h, const Block *b, const ProjectCoefficients *k,
                   const WsgAudioBuffer *in, WsgAudioBuffer *out, unsigned n) {
    const unsigned nc = s->channels;
    const int muted = (k->mode == 2u);
    const int user_bypass = (k->mode == 1u);

    if (k->mode == 0u && s->cursor + n >= RFS_D) {
        uint64_t prev_hops = s->cursor / RFS_H;
        uint64_t next_hops = (s->cursor + n) / RFS_H;
        if (next_hops > prev_hops) {
            uint32_t prev_faults = s->fault.fault_count;
            (void)wsg_fault_controller_hop(&s->fault, k->epoch,
                                           (uint32_t)wsg_telemetry_epoch(s->session),
                                           s->cursor + n, b->ready);
            if (s->fault.fault_count > prev_faults) ++s->fault_events;
        }
    }
    if (s->fault.flap_locked) s->subcode = SUB_FLAP_LOCKED;

    for (unsigned i = 0; i < n; ++i) {
        float x_in[2] = {0.f, 0.f}, y_wet[2] = {0.f, 0.f}, y_out[2] = {0.f, 0.f};
        for (unsigned c = 0; c < nc; ++c)
            x_in[c] = wsg_sanitize_float(wsg_load_sample(in + c, i));

        unsigned avail = (i >= b->pre && i - b->pre < b->valid) ? (b->pre + b->valid - i) : 0u;
        int want_wet = (!s->fault.flap_locked && b->ready && avail > RFS_K);
        int have_tail = 0;
        if (avail > 0u) {
            for (unsigned c = 0; c < nc; ++c) y_wet[c] = b->wet[c][i] * k->wet_trim;
            have_tail = 1;
        } else if (i < s->cached) {
            for (unsigned c = 0; c < nc; ++c) y_wet[c] = h->tail[c][i] * k->wet_trim;
            have_tail = 1;
        }

        WsgFaultAction act = want_wet ? WSG_FAULT_ACTION_WET : WSG_FAULT_ACTION_BYPASS_DRY;
        WsgBypassReason r = wsg_bypass_line_step_action(
            &s->line, x_in, muted, user_bypass, act, have_tail ? y_wet : NULL, y_out);
        if (i + 1u == n && r == WSG_BYPASS_COMPUTE_UNAVAILABLE && s->auto_blocks < 65535u)
            ++s->auto_blocks;
        for (unsigned c = 0; c < nc; ++c)
            wsg_store_sample(out + c, i, y_out[c]);
    }

    unsigned keep = (b->pre + b->valid > n) ? (b->pre + b->valid - n) : 0u;
    if (keep > RFS_K) keep = RFS_K;
    unsigned old = (s->cached > n) ? (s->cached - n) : 0u;
    for (unsigned c = 0; c < nc; ++c) {
        if (keep) memcpy(h->tail[c], b->wet[c] + n, keep * sizeof(float));
        else if (old) memmove(h->tail[c], h->tail[c] + n, old * sizeof(float));
    }
    s->cached = keep ? keep : old;
    s->cursor += n;
}

static void publish_telemetry(Stream *s, ProjectHistory *h, const ProjectCoefficients *k, uint64_t cycles) {
    WsgComputeTelemetryV1 t;
    memset(&t, 0, sizeof t);
    t.epoch = k->binding_epoch;
    t.topology = 4u; /* waveform_stream */
    t.active_backend = s->connected ? 3u : 0u;
    t.fault_policy = 0u; /* bypass_dry */
    t.subcode = (uint8_t)(s->subcode <= 5u ? s->subcode : SUB_NO_ACCELD);
    t.live_locked = 1u;
    t.fault_event_count = s->fault_events;
    if (cycles > s->peak_cycles)
        s->peak_cycles = cycles > UINT32_MAX ? UINT32_MAX : (uint32_t)cycles;
    t.max_callback_cycles = s->peak_cycles;
    wsg_compute_publish(h->compute, &t);

    WsgBypassReason reason = (k->mode == 2u) ? WSG_BYPASS_MUTED :
                             (k->mode == 1u) ? WSG_BYPASS_USER :
                             (s->line.last_reason == WSG_BYPASS_NONE && s->connected)
                             ? WSG_BYPASS_NONE : WSG_BYPASS_COMPUTE_UNAVAILABLE;
    uint32_t flags = wsg_telemetry_pack_bypass_flags(0u, (uint32_t)reason, s->auto_blocks);
    uint32_t seq = wsg_telemetry_load_u32(h->compute + 2) >> 1;
    wsg_telemetry_write(h->meters, seq, t.epoch, flags, s->channels, NULL, NULL, 0, 0, 0, NULL);
}

static int valid_state(const Stream *s, const ProjectHistory *h, unsigned nc,
                       uint32_t rate, uint32_t epoch) {
    return s->owner == (uintptr_t)h && s->channels == nc && s->rate == rate &&
           s->coef_epoch == epoch && s->cached <= RFS_K &&
           s->line.main_channels == nc && s->line.delay_samples == PROJECT_LATENCY &&
           s->line.ring_frames_cap == 2u * PROJECT_LATENCY;
}

void RunRFS0(const WsgAudioBuffer *in, int64_t ni, int64_t frames, WsgAudioBuffer *out,
             int64_t no, WsgLinuxEnvironment *env, const char *coefs, char *state,
             WsgExternal *external, const WsgLinuxTime *timing) {
    (void)env; (void)external; (void)timing;
    if (!wsg_descriptor_span(out, no, frames)) return;
    uint64_t entry = __rdtsc();
    unsigned n = (unsigned)frames, nc = (unsigned)no, saved = wsg_fp_guard_enter();
    ProjectCoefficients k = {0};
    if (coefs) memcpy(&k, coefs, sizeof k);
    if (!state || ((uintptr_t)state & 3u) || ni != no || nc == 0 || nc > 2 ||
        !wsg_descriptor_span(in, ni, frames) || !stream_rate(k.rate) || !k.epoch || !k.binding_epoch ||
        k.mode > 2u || !wsg_bypass_float_is_finite(k.wet_trim) ||
        !(k.wet_trim >= .001f && k.wet_trim <= 4.f) ||
        !wsg_check_audio(in, nc, out, nc, n, nc)) {
        wsg_zero_outputs(out, no, frames);
        wsg_fp_guard_leave(saved);
        return;
    }

    ProjectHistory *h = (ProjectHistory *)state;
    Stream s;
    memcpy(&s, h->control, sizeof s);
    s.line.ring_storage = &h->dry[0][0];
    if (!valid_state(&s, h, nc, k.rate, k.epoch)) {
        if (s.owner == (uintptr_t)h && s.channels >= 1u && s.channels <= 2u)
            release_slots(&s);
        memset(&s, 0, sizeof s);
        memset(h->tail, 0, sizeof h->tail);
        s.owner = (uintptr_t)h;
        s.channels = nc;
        s.rate = k.rate;
        s.coef_epoch = k.epoch;
        wsg_bypass_line_init_ex(&s.line, nc, PROJECT_LATENCY, &h->dry[0][0],
                                2u * PROJECT_LATENCY, RFS_K, 1);
        wsg_fault_controller_init(&s.fault, WSG_FAULT_BYPASS_DRY, k.rate);
    }

    Block b;
    memset(&b, 0, sizeof b);
    uint64_t now_ns = 0;
    transfer(&s, &b, in, n, k.mode, &now_ns);
    render(&s, h, &b, &k, in, out, n);
    publish_telemetry(&s, h, &k, __rdtsc() - entry);
    memcpy(h->control, &s, sizeof s);
    wsg_fp_guard_leave(saved);
}
