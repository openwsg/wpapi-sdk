#ifndef OPENWSG_WSG_CUE_LINK_H
#define OPENWSG_WSG_CUE_LINK_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

/* Generic local control-plane Cue Link (headphone / monitor solo & audition)
 * shared-memory POD contract.
 *
 * Pure C11 / C++17 header with zero dependency on sfwp/, Windows headers,
 * WPAPI / SoundGrid DSP wire protocols, or WsgSpectrumHeader.
 * Suitable strictly for non-RT control-plane coordination (never call OS
 * synchronization or memory allocation from the audio callback).
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WSG_STATIC_ASSERT
#ifdef __cplusplus
#define WSG_STATIC_ASSERT static_assert
#else
#define WSG_STATIC_ASSERT _Static_assert
#endif
#endif

enum {
    WSG_CUE_LINK_MAGIC                      = 0x53464355u, /* 'SFCU' */
    WSG_CUE_LINK_VERSION                    = 1u,
    WSG_CUE_LINK_DEFAULT_LEASE_MS           = 500u,
    WSG_CUE_LINK_DEFAULT_RECEIVER_TIMEOUT_MS = 1500u,
    WSG_CUE_LINK_MAX_LEASE_MS               = 2000u,
    WSG_CUE_LINK_LABEL_CAPACITY             = 32u,
    WSG_CUE_LINK_MAX_SHAPE                  = 64u,
    WSG_CUE_LINK_SEQ_RING                   = 0x7fffffffu
};

typedef enum WsgCueLinkMode {
    WSG_CUE_MODE_NONE          = 0u,
    WSG_CUE_MODE_BAND_SOLO     = 1u,
    WSG_CUE_MODE_AUDITION_BAND = 2u,
    WSG_CUE_MODE_AUDITION_FREE = 3u,
    WSG_CUE_MODE_MAX           = 3u
} WsgCueLinkMode;

typedef enum WsgCueLinkRoute {
    WSG_CUE_ROUTE_STEREO = 0u,
    WSG_CUE_ROUTE_LEFT   = 1u,
    WSG_CUE_ROUTE_RIGHT  = 2u,
    WSG_CUE_ROUTE_MID    = 3u,
    WSG_CUE_ROUTE_SIDE   = 4u,
    WSG_CUE_ROUTE_MAX    = 4u
} WsgCueLinkRoute;

typedef enum WsgCueLinkFlags {
    WSG_CUE_FLAG_NONE           = 0u,
    WSG_CUE_FLAG_MOMENTARY_ONLY = 1u << 0
} WsgCueLinkFlags;

/* Fixed-size 80-byte generic cue listening payload (4-byte aligned, zero holes). */
typedef struct WsgCueLinkPayload {
    uint32_t active;                                 /* 0 = pass-through, 1 = cueing */
    uint32_t mode;                                   /* WsgCueLinkMode */
    uint32_t shape;                                  /* Plugin-defined filter shape id (0..64) */
    uint32_t route;                                  /* WsgCueLinkRoute */
    float    hz;                                     /* Center / cutoff frequency in Hz */
    float    q;                                      /* Filter Q factor */
    float    slope;                                  /* Filter slope in dB/oct */
    float    solo_gain_db;                           /* Trim gain in dB */
    float    key_low_hz;                             /* Optional sidechain/audition low bound Hz */
    float    key_high_hz;                            /* Optional sidechain/audition high bound Hz */
    char     source_label[WSG_CUE_LINK_LABEL_CAPACITY]; /* UTF-8 NUL-terminated label */
    uint32_t flags;                                  /* WsgCueLinkFlags bitmask */
    uint32_t reserved0;                              /* Must be 0 */
} WsgCueLinkPayload;

/* Fixed-size 160-byte shared-memory block with independent receiver and sender
 * seqlocks so receiver heartbeats never collide with sender cue publishes. */
typedef struct WsgCueLinkSharedBlock {
    /* Header (8 bytes, offset 0) */
    uint32_t magic;                                  /* WSG_CUE_LINK_MAGIC ('SFCU') */
    uint32_t version;                                /* WSG_CUE_LINK_VERSION (1) */

    /* Receiver slot (32 bytes, offset 8, 8-byte aligned) */
    uint32_t receiver_seq;                           /* Odd while writing, even non-zero committed */
    uint32_t receiver_pid;                           /* Owning receiver OS PID */
    uint64_t receiver_instance_id;                   /* Owning receiver instance id */
    uint64_t receiver_heartbeat_ms;                  /* Monotonic ms timestamp */
    uint32_t receiver_seq_commit;                    /* Mirrors receiver_seq on commit */
    uint32_t receiver_reserved;                      /* Writer lock ms (low 32); 0 when free */

    /* Sender + payload slot (120 bytes, offset 40, 8-byte aligned) */
    uint32_t seq;                                    /* Odd while writing, even non-zero committed */
    uint32_t sender_pid;                             /* Active sender OS PID */
    uint64_t sender_instance_id;                     /* Active sender instance id */
    uint64_t sender_heartbeat_ms;                    /* Monotonic ms timestamp */
    uint32_t lease_ms;                               /* Sender lease duration (default 500 ms) */
    uint32_t sender_reserved;                        /* Writer lock ms (low 32); 0 when free */
    WsgCueLinkPayload payload;                       /* 80 bytes (offset 72..152) */
    uint32_t seq_commit;                             /* Mirrors seq on commit (offset 152) */
    uint32_t tail_reserved;                          /* Payload digest; 0 before first publish */
} WsgCueLinkSharedBlock;

WSG_STATIC_ASSERT(sizeof(WsgCueLinkPayload) == 80u, "WsgCueLinkPayload must be 80 bytes");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkPayload, source_label) == 40u, "source_label offset");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkPayload, flags) == 72u, "flags offset");
WSG_STATIC_ASSERT(sizeof(WsgCueLinkSharedBlock) == 160u, "WsgCueLinkSharedBlock must be 160 bytes");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkSharedBlock, receiver_seq) == 8u, "receiver_seq offset");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkSharedBlock, receiver_seq_commit) == 32u, "receiver_seq_commit offset");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkSharedBlock, seq) == 40u, "seq offset");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkSharedBlock, payload) == 72u, "payload offset");
WSG_STATIC_ASSERT(offsetof(WsgCueLinkSharedBlock, seq_commit) == 152u, "seq_commit offset");

static inline void wsg_cue_link_payload_init(WsgCueLinkPayload *p) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

static inline void wsg_cue_link_set_label(WsgCueLinkPayload *p, const char *label) {
    size_t i = 0u;
    if (!p) return;
    memset(p->source_label, 0, sizeof(p->source_label));
    if (!label) return;
    while (i + 1u < sizeof(p->source_label) && label[i] != '\0') {
        p->source_label[i] = label[i];
        ++i;
    }
    p->source_label[i] = '\0';
}

/* A command comes from shared memory. Do not let finite-math optimizations
 * assume these untrusted float representations are ordinary numbers. */
static inline int wsg_cue_link_finite(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return ((bits >> 23) & 0xffu) != 0xffu;
}

static inline int wsg_cue_link_payload_is_valid(const WsgCueLinkPayload *p) {
    if (!p) return 0;
    if (p->active > 1u) return 0;
    if (p->mode > (uint32_t)WSG_CUE_MODE_MAX) return 0;
    if (p->shape > (uint32_t)WSG_CUE_LINK_MAX_SHAPE) return 0;
    if (p->route > (uint32_t)WSG_CUE_ROUTE_MAX) return 0;

    if (!wsg_cue_link_finite(p->hz) || !wsg_cue_link_finite(p->q) ||
        !wsg_cue_link_finite(p->slope) || !wsg_cue_link_finite(p->solo_gain_db) ||
        !wsg_cue_link_finite(p->key_low_hz) || !wsg_cue_link_finite(p->key_high_hz)) {
        return 0;
    }

    if (p->active == 1u) {
        if (p->mode == (uint32_t)WSG_CUE_MODE_NONE) return 0;
        if (p->hz < 1.0f || p->hz > 192000.0f) return 0;
        if (p->q < 0.01f || p->q > 200.0f) return 0;
    } else {
        if (p->hz < 0.0f || p->hz > 192000.0f) return 0;
        if (p->q < 0.0f || p->q > 200.0f) return 0;
    }

    if (p->slope < 0.0f || p->slope > 192.0f) return 0;
    if (p->solo_gain_db < -120.0f || p->solo_gain_db > 36.0f) return 0;
    if (p->key_low_hz < 0.0f || p->key_low_hz > 192000.0f) return 0;
    if (p->key_high_hz < 0.0f || p->key_high_hz > 192000.0f) return 0;
    if (p->key_low_hz > 0.0f && p->key_high_hz > 0.0f && p->key_low_hz > p->key_high_hz) {
        return 0;
    }
    return 1;
}

static inline void wsg_cue_link_block_init(WsgCueLinkSharedBlock *blk) {
    if (!blk) return;
    memset(blk, 0, sizeof(*blk));
    blk->version = (uint32_t)WSG_CUE_LINK_VERSION;
    blk->receiver_seq = 2u;
    blk->receiver_seq_commit = 2u;
    blk->seq = 2u;
    blk->seq_commit = 2u;
    blk->lease_ms = (uint32_t)WSG_CUE_LINK_DEFAULT_LEASE_MS;
#if defined(__GNUC__) || defined(__clang__)
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&blk->magic, (uint32_t)WSG_CUE_LINK_MAGIC, __ATOMIC_RELEASE);
#elif defined(_MSC_VER)
    _InterlockedExchange((volatile long *)&blk->magic, (long)WSG_CUE_LINK_MAGIC);
#else
    blk->magic = (uint32_t)WSG_CUE_LINK_MAGIC;
#endif
}

static inline int wsg_cue_link_is_lease_alive(uint64_t now_ms, uint64_t hb_ms, uint32_t lease_ms) {
    uint32_t clamped_lease;
    if (hb_ms == 0u || lease_ms == 0u) return 0;
    if (now_ms < hb_ms) return 0;
    clamped_lease = lease_ms > (uint32_t)WSG_CUE_LINK_MAX_LEASE_MS
                        ? (uint32_t)WSG_CUE_LINK_MAX_LEASE_MS
                        : lease_ms;
    return (now_ms - hb_ms) <= (uint64_t)clamped_lease ? 1 : 0;
}

/* Advance committed even non-zero seqlock on {2, 4, ..., 0xfffffffe}, wrapping 0xfffffffe -> 2. */
static inline uint32_t wsg_cue_link_next_even_seq(uint32_t prev_even) {
    if (prev_even < 2u || (prev_even & 1u) != 0u || prev_even >= 0xfffffffeu) {
        return 2u;
    }
    return prev_even + 2u;
}

#ifdef __cplusplus
}
#endif

#endif /* OPENWSG_WSG_CUE_LINK_H */
