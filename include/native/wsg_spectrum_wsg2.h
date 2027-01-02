#ifndef OPENWSG_WSG_SPECTRUM_WSG2_H
#define OPENWSG_WSG_SPECTRUM_WSG2_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "wsg_telemetry_wsgt.h"

/* ==========================================================================
 * v2 Variable-Length High-Res Telemetry Header (ExternalReq / ChainBufs DMA)
 * ==========================================================================
 * Supports arbitrary RTA bin counts (e.g. 256/512/1024/2048), per-band GR
 * (e.g. 24-band dynamic EQ), and spectral dynamics bins in either float32 or
 * int16 Q8.8 dB format, protected by an even/odd seqlock + seq_commit trailer.
 * Wire layout: [WsgSpectrumHeader (88 B)] [rta] [band_gr] [spectral] [pad0..2] [uint32 seq_commit]
 */

#ifdef __cplusplus
extern "C" {
#endif

enum {
    WSG_SPECTRUM_MAGIC         = 0x57534732u, /* 'WSG2' */
    WSG_SPECTRUM_VERSION       = 2u,
    WSG_SPECTRUM_FMT_F32       = 0u,
    WSG_SPECTRUM_FMT_Q8_8      = 1u,
    WSG_SPECTRUM_MAX_RTA_BINS  = 4096u,
    WSG_SPECTRUM_MAX_BAND_GR   = 64u,
    WSG_SPECTRUM_MAX_SPEC_BINS = 4096u
};

typedef struct WsgSpectrumHeader {
    uint32_t magic;          /* WSG_SPECTRUM_MAGIC */
    uint32_t version;        /* WSG_SPECTRUM_VERSION */
    uint32_t seq;            /* Seqlock: odd while writing, even >= 2 when committed */
    uint32_t epoch;          /* Binding / configuration epoch */
    uint32_t flags;          /* WsgTelemetryFlags bitmask */
    uint32_t payload_format; /* WSG_SPECTRUM_FMT_F32 (0) or WSG_SPECTRUM_FMT_Q8_8 (1) */
    uint32_t channels;       /* Active channels (0..4) */
    uint32_t rta_bins;       /* RTA bin count (0..4096) */
    uint32_t band_gr_count;  /* Band GR count (0..64) */
    uint32_t spectral_bins;  /* Spectral dynamics bin count (0..4096) */
    uint32_t payload_bytes;  /* 4-byte aligned payload size */
    uint32_t total_bytes;    /* sizeof(WsgSpectrumHeader) + payload_bytes + 4 */
    float    peak[WSG_TELEMETRY_MAX_CHANNELS];
    float    rms[WSG_TELEMETRY_MAX_CHANNELS];
    uint32_t clip_mask;
    float    gr_db;
} WsgSpectrumHeader;

WSG_STATIC_ASSERT(sizeof(WsgSpectrumHeader) == 88u &&
                  offsetof(WsgSpectrumHeader, seq) == 8u &&
                  offsetof(WsgSpectrumHeader, total_bytes) == 44u,
                  "WsgSpectrumHeader must be 22 uint32 words (88 bytes)");

static inline int16_t wsg_spectrum_db_to_q8_8(float db) {
    const float clamped = wsg_telemetry_sanitize_db(db, -120.0f);
    const float scaled = clamped * 256.0f;
    if (scaled < -32768.0f) return (int16_t)-32768;
    if (scaled > 32767.0f) return (int16_t)32767;
    return (int16_t)(scaled >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f));
}

static inline float wsg_spectrum_q8_8_to_db(int16_t q) {
    return (float)q / 256.0f;
}

static inline size_t wsg_spectrum_payload_bytes(uint32_t fmt,
                                                uint32_t rta_bins,
                                                uint32_t band_gr_count,
                                                uint32_t spectral_bins) {
    size_t elem_bytes;
    size_t count;
    size_t raw;
    if ((fmt != (uint32_t)WSG_SPECTRUM_FMT_F32 && fmt != (uint32_t)WSG_SPECTRUM_FMT_Q8_8) ||
        rta_bins > (uint32_t)WSG_SPECTRUM_MAX_RTA_BINS ||
        band_gr_count > (uint32_t)WSG_SPECTRUM_MAX_BAND_GR ||
        spectral_bins > (uint32_t)WSG_SPECTRUM_MAX_SPEC_BINS) {
        return 0u;
    }
    elem_bytes = (fmt == (uint32_t)WSG_SPECTRUM_FMT_F32) ? 4u : 2u;
    count = (size_t)rta_bins + (size_t)band_gr_count + (size_t)spectral_bins;
    raw = count * elem_bytes;
    return (raw + 3u) & ~(size_t)3u;
}

static inline size_t wsg_spectrum_total_bytes(uint32_t fmt,
                                              uint32_t rta_bins,
                                              uint32_t band_gr_count,
                                              uint32_t spectral_bins) {
    if ((fmt != (uint32_t)WSG_SPECTRUM_FMT_F32 && fmt != (uint32_t)WSG_SPECTRUM_FMT_Q8_8) ||
        rta_bins > (uint32_t)WSG_SPECTRUM_MAX_RTA_BINS ||
        band_gr_count > (uint32_t)WSG_SPECTRUM_MAX_BAND_GR ||
        spectral_bins > (uint32_t)WSG_SPECTRUM_MAX_SPEC_BINS) {
        return 0u;
    }
    return sizeof(WsgSpectrumHeader) +
           wsg_spectrum_payload_bytes(fmt, rta_bins, band_gr_count, spectral_bins) +
           sizeof(uint32_t);
}

static inline size_t wsg_spectrum_write(void *dst,
                                        size_t dst_bytes,
                                        uint32_t seq,
                                        uint32_t epoch,
                                        uint32_t flags,
                                        uint32_t payload_format,
                                        uint32_t channels,
                                        const float *peak,
                                        const float *rms,
                                        uint32_t clip_mask,
                                        float gr_db,
                                        uint32_t rta_bins,
                                        const float *rta_db,
                                        uint32_t band_gr_count,
                                        const float *band_gr_db,
                                        uint32_t spectral_bins,
                                        const float *spectral_db) {
    WsgSpectrumHeader hdr;
    size_t pay_bytes;
    size_t tot_bytes;
    uint32_t seq_even;
    uint32_t seq_begin;
    uint32_t i;
    uint32_t ch;
    unsigned char *out_bytes;
    size_t pos;
    if (!dst || seq == 0u) return 0u;
    tot_bytes = wsg_spectrum_total_bytes(payload_format, rta_bins, band_gr_count, spectral_bins);
    if (tot_bytes == 0u || tot_bytes > dst_bytes) return 0u;
    pay_bytes = wsg_spectrum_payload_bytes(payload_format, rta_bins, band_gr_count, spectral_bins);

    seq_even = wsg_telemetry_encode_seq(seq);
    if (seq_even == 0u) return 0u;
    seq_begin = seq_even - 1u;
    out_bytes = (unsigned char *)dst;
    /* Invalidate both head seq and trailer seq_commit BEFORE mutating payload
     * words so a forward linear DMA snapshot cannot pair old head with old tail. */
    wsg_telemetry_store_u32(out_bytes + offsetof(WsgSpectrumHeader, seq), seq_begin);
    wsg_telemetry_store_u32(out_bytes + tot_bytes - sizeof(uint32_t), seq_begin);
    wsg_telemetry_barrier_release();

    memset(&hdr, 0, sizeof(hdr));
    ch = channels <= (uint32_t)WSG_TELEMETRY_MAX_CHANNELS
             ? channels
             : (uint32_t)WSG_TELEMETRY_MAX_CHANNELS;
    hdr.magic = (uint32_t)WSG_SPECTRUM_MAGIC;
    hdr.version = (uint32_t)WSG_SPECTRUM_VERSION;
    hdr.seq = seq_begin;
    hdr.epoch = epoch;
    hdr.flags = flags;
    hdr.payload_format = payload_format;
    hdr.channels = ch;
    hdr.rta_bins = rta_bins;
    hdr.band_gr_count = band_gr_count;
    hdr.spectral_bins = spectral_bins;
    hdr.payload_bytes = (uint32_t)pay_bytes;
    hdr.total_bytes = (uint32_t)tot_bytes;
    hdr.clip_mask = clip_mask & ((1u << (uint32_t)WSG_TELEMETRY_MAX_CHANNELS) - 1u);
    for (i = 0u; i < ch; ++i) {
        const float p = peak ? wsg_telemetry_sanitize_nonneg(peak[i]) : 0.0f;
        const float r = rms ? wsg_telemetry_sanitize_nonneg(rms[i]) : 0.0f;
        hdr.peak[i] = p;
        hdr.rms[i] = r;
        if (p >= 1.0f) hdr.clip_mask |= (1u << i);
    }
    hdr.gr_db = wsg_telemetry_sanitize_gr(gr_db);
    for (pos = 0u; pos < sizeof(WsgSpectrumHeader); pos += sizeof(uint32_t)) {
        uint32_t word = 0u;
        if (pos == offsetof(WsgSpectrumHeader, seq)) continue;
        memcpy(&word, (const unsigned char *)&hdr + pos, sizeof(word));
        wsg_telemetry_store_relaxed(out_bytes + pos, word);
    }

    pos = sizeof(WsgSpectrumHeader);
    if (payload_format == (uint32_t)WSG_SPECTRUM_FMT_F32) {
        for (i = 0u; i < rta_bins; ++i) {
            const float v = rta_db ? wsg_telemetry_sanitize_db(rta_db[i], -120.0f) : -120.0f;
            uint32_t word = 0u;
            memcpy(&word, &v, sizeof(word));
            wsg_telemetry_store_relaxed(out_bytes + pos, word);
            pos += sizeof(word);
        }
        for (i = 0u; i < band_gr_count; ++i) {
            const float v = band_gr_db ? wsg_telemetry_sanitize_gr(band_gr_db[i]) : 0.0f;
            uint32_t word = 0u;
            memcpy(&word, &v, sizeof(word));
            wsg_telemetry_store_relaxed(out_bytes + pos, word);
            pos += sizeof(word);
        }
        for (i = 0u; i < spectral_bins; ++i) {
            const float v = spectral_db ? wsg_telemetry_sanitize_db(spectral_db[i], -120.0f) : -120.0f;
            uint32_t word = 0u;
            memcpy(&word, &v, sizeof(word));
            wsg_telemetry_store_relaxed(out_bytes + pos, word);
            pos += sizeof(word);
        }
    } else {
        uint32_t pack_word = 0u;
        uint32_t half = 0u;
        for (i = 0u; i < rta_bins; ++i) {
            const int16_t q = rta_db ? wsg_spectrum_db_to_q8_8(rta_db[i]) : wsg_spectrum_db_to_q8_8(-120.0f);
            const uint32_t uq = (uint32_t)(uint16_t)q;
            if (half == 0u) { pack_word = uq; half = 1u; }
            else { wsg_telemetry_store_relaxed(out_bytes + pos, pack_word | (uq << 16u)); pos += sizeof(uint32_t); pack_word = 0u; half = 0u; }
        }
        for (i = 0u; i < band_gr_count; ++i) {
            const int16_t q = band_gr_db ? wsg_spectrum_db_to_q8_8(wsg_telemetry_sanitize_gr(band_gr_db[i])) : (int16_t)0;
            const uint32_t uq = (uint32_t)(uint16_t)q;
            if (half == 0u) { pack_word = uq; half = 1u; }
            else { wsg_telemetry_store_relaxed(out_bytes + pos, pack_word | (uq << 16u)); pos += sizeof(uint32_t); pack_word = 0u; half = 0u; }
        }
        for (i = 0u; i < spectral_bins; ++i) {
            const int16_t q = spectral_db ? wsg_spectrum_db_to_q8_8(spectral_db[i]) : wsg_spectrum_db_to_q8_8(-120.0f);
            const uint32_t uq = (uint32_t)(uint16_t)q;
            if (half == 0u) { pack_word = uq; half = 1u; }
            else { wsg_telemetry_store_relaxed(out_bytes + pos, pack_word | (uq << 16u)); pos += sizeof(uint32_t); pack_word = 0u; half = 0u; }
        }
        if (half != 0u) {
            wsg_telemetry_store_relaxed(out_bytes + pos, pack_word);
            pos += sizeof(uint32_t);
        }
    }
    while (pos < sizeof(WsgSpectrumHeader) + pay_bytes) {
        wsg_telemetry_store_relaxed(out_bytes + pos, 0u);
        pos += sizeof(uint32_t);
    }
    wsg_telemetry_barrier_release();
    wsg_telemetry_store_u32(out_bytes + pos, seq_even);
    wsg_telemetry_barrier_release();
    wsg_telemetry_store_u32(out_bytes + offsetof(WsgSpectrumHeader, seq), seq_even);
    wsg_telemetry_barrier_release();
    return tot_bytes;
}

static inline void wsg_spectrum_zero_outputs(WsgSpectrumHeader *out_hdr,
                                             float *out_rta_db, uint32_t rta_cap,
                                             float *out_band_gr_db, uint32_t band_gr_cap,
                                             float *out_spectral_db, uint32_t spectral_cap) {
    if (out_hdr) memset(out_hdr, 0, sizeof(*out_hdr));
    if (out_rta_db && rta_cap > 0u) memset(out_rta_db, 0, (size_t)rta_cap * sizeof(float));
    if (out_band_gr_db && band_gr_cap > 0u) memset(out_band_gr_db, 0, (size_t)band_gr_cap * sizeof(float));
    if (out_spectral_db && spectral_cap > 0u) memset(out_spectral_db, 0, (size_t)spectral_cap * sizeof(float));
}

static inline int wsg_spectrum_read_checked(const void *src,
                                            size_t src_bytes,
                                            uint32_t expected_epoch,
                                            uint32_t last_seq,
                                            WsgSpectrumHeader *out_hdr,
                                            float *out_rta_db,
                                            uint32_t rta_cap,
                                            float *out_band_gr_db,
                                            uint32_t band_gr_cap,
                                            float *out_spectral_db,
                                            uint32_t spectral_cap) {
    WsgSpectrumHeader hdr;
    const unsigned char *in_bytes;
    size_t expected_pay;
    size_t expected_tot;
    uint32_t seq_begin = 0u;
    uint32_t seq_commit = 0u;
    uint32_t seq_after = 0u;
    uint32_t seq_commit_after = 0u;
    uint32_t i;
    size_t pos;
    int payload_bad = 0;
    if (!src || !out_hdr || src_bytes < sizeof(WsgSpectrumHeader) + sizeof(uint32_t)) {
        return (int)WSG_TELEM_ERR_NULL;
    }
    in_bytes = (const unsigned char *)src;
    seq_begin = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
    if (seq_begin == 0u || (seq_begin & 1u) != 0u) {
        wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
        return (int)WSG_TELEM_ERR_TORN;
    }
    for (pos = 0u; pos < sizeof(hdr); pos += sizeof(uint32_t)) {
        const uint32_t word = wsg_telemetry_load_relaxed(in_bytes + pos);
        memcpy((unsigned char *)&hdr + pos, &word, sizeof(word));
    }
    if (hdr.seq != seq_begin) {
        wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
        return (int)WSG_TELEM_ERR_TORN;
    }
    if (hdr.magic != (uint32_t)WSG_SPECTRUM_MAGIC) {
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        if (seq_after != seq_begin) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_MAGIC;
    }
    if (hdr.version != (uint32_t)WSG_SPECTRUM_VERSION) {
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        if (seq_after != seq_begin) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_VERSION;
    }
    if (hdr.channels > (uint32_t)WSG_TELEMETRY_MAX_CHANNELS ||
        hdr.rta_bins > (uint32_t)WSG_SPECTRUM_MAX_RTA_BINS ||
        hdr.band_gr_count > (uint32_t)WSG_SPECTRUM_MAX_BAND_GR ||
        hdr.spectral_bins > (uint32_t)WSG_SPECTRUM_MAX_SPEC_BINS) {
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        if (seq_after != seq_begin) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_RANGE;
    }
    expected_tot = wsg_spectrum_total_bytes(hdr.payload_format, hdr.rta_bins, hdr.band_gr_count, hdr.spectral_bins);
    if (expected_tot == 0u || expected_tot > src_bytes) {
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        if (seq_after != seq_begin) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_RANGE;
    }
    expected_pay = wsg_spectrum_payload_bytes(hdr.payload_format, hdr.rta_bins, hdr.band_gr_count, hdr.spectral_bins);
    if (hdr.payload_bytes != (uint32_t)expected_pay || hdr.total_bytes != (uint32_t)expected_tot) {
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        if (seq_after != seq_begin) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_RANGE;
    }
    /* Check epoch and stale seq BEFORE overwriting caller's reused output buffers so
     * benign WSG_TELEM_ERR_STALE_SEQ preserves caller's previous valid data intact. */
    if (expected_epoch != 0u && hdr.epoch != expected_epoch) {
        seq_commit = wsg_telemetry_load_u32(in_bytes + expected_tot - sizeof(uint32_t));
        wsg_telemetry_barrier_acquire();
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        seq_commit_after = wsg_telemetry_load_u32(in_bytes + expected_tot - sizeof(uint32_t));
        wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
        if (seq_commit != seq_begin || seq_after != seq_begin || seq_commit_after != seq_begin) {
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_EPOCH;
    }
    if (!wsg_telemetry_seq_is_newer(hdr.seq, last_seq)) {
        seq_commit = wsg_telemetry_load_u32(in_bytes + expected_tot - sizeof(uint32_t));
        wsg_telemetry_barrier_acquire();
        seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
        seq_commit_after = wsg_telemetry_load_u32(in_bytes + expected_tot - sizeof(uint32_t));
        if (seq_commit != seq_begin || seq_after != seq_begin || seq_commit_after != seq_begin) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_TORN;
        }
        return (int)WSG_TELEM_ERR_STALE_SEQ;
    }
    /* Copy payload ONCE from shared DMA memory into private/caller buffers before validation
     * (true seqlock: zero double-fetch TOCTOU). */
    pos = sizeof(WsgSpectrumHeader);
    if (hdr.payload_format == (uint32_t)WSG_SPECTRUM_FMT_F32) {
        for (i = 0u; i < hdr.rta_bins; ++i) {
            const uint32_t word = wsg_telemetry_load_relaxed(in_bytes + pos);
            float v = 0.0f;
            memcpy(&v, &word, sizeof(v));
            if (out_rta_db && i < rta_cap) out_rta_db[i] = v;
            else if (!wsg_telemetry_float_is_finite(v)) payload_bad = 1;
            pos += sizeof(uint32_t);
        }
        for (i = 0u; i < hdr.band_gr_count; ++i) {
            const uint32_t word = wsg_telemetry_load_relaxed(in_bytes + pos);
            float v = 0.0f;
            memcpy(&v, &word, sizeof(v));
            if (out_band_gr_db && i < band_gr_cap) out_band_gr_db[i] = v;
            else if (!wsg_telemetry_float_is_finite(v) || v > 0.0f) payload_bad = 1;
            pos += sizeof(uint32_t);
        }
        for (i = 0u; i < hdr.spectral_bins; ++i) {
            const uint32_t word = wsg_telemetry_load_relaxed(in_bytes + pos);
            float v = 0.0f;
            memcpy(&v, &word, sizeof(v));
            if (out_spectral_db && i < spectral_cap) out_spectral_db[i] = v;
            else if (!wsg_telemetry_float_is_finite(v)) payload_bad = 1;
            pos += sizeof(uint32_t);
        }
    } else {
        uint32_t cached_word = 0u;
        uint32_t half = 0u;
        for (i = 0u; i < hdr.rta_bins; ++i) {
            int16_t q;
            float v;
            if (half == 0u) {
                cached_word = wsg_telemetry_load_relaxed(in_bytes + pos);
                pos += sizeof(uint32_t);
                q = (int16_t)(uint16_t)(cached_word & 0xFFFFu);
                half = 1u;
            } else {
                q = (int16_t)(uint16_t)(cached_word >> 16u);
                half = 0u;
            }
            v = wsg_spectrum_q8_8_to_db(q);
            if (out_rta_db && i < rta_cap) out_rta_db[i] = v;
        }
        for (i = 0u; i < hdr.band_gr_count; ++i) {
            int16_t q;
            float v;
            if (half == 0u) {
                cached_word = wsg_telemetry_load_relaxed(in_bytes + pos);
                pos += sizeof(uint32_t);
                q = (int16_t)(uint16_t)(cached_word & 0xFFFFu);
                half = 1u;
            } else {
                q = (int16_t)(uint16_t)(cached_word >> 16u);
                half = 0u;
            }
            v = wsg_spectrum_q8_8_to_db(q);
            if (out_band_gr_db && i < band_gr_cap) out_band_gr_db[i] = v;
            else if (q > 0) payload_bad = 1;
        }
        for (i = 0u; i < hdr.spectral_bins; ++i) {
            int16_t q;
            float v;
            if (half == 0u) {
                cached_word = wsg_telemetry_load_relaxed(in_bytes + pos);
                pos += sizeof(uint32_t);
                q = (int16_t)(uint16_t)(cached_word & 0xFFFFu);
                half = 1u;
            } else {
                q = (int16_t)(uint16_t)(cached_word >> 16u);
                half = 0u;
            }
            v = wsg_spectrum_q8_8_to_db(q);
            if (out_spectral_db && i < spectral_cap) out_spectral_db[i] = v;
        }
    }
    seq_commit = wsg_telemetry_load_u32(in_bytes + expected_tot - sizeof(uint32_t));
    wsg_telemetry_barrier_acquire();
    seq_after = wsg_telemetry_load_u32(in_bytes + offsetof(WsgSpectrumHeader, seq));
    seq_commit_after = wsg_telemetry_load_u32(in_bytes + expected_tot - sizeof(uint32_t));
    if (seq_commit != seq_begin || seq_after != seq_begin || seq_commit_after != seq_begin) {
        wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
        return (int)WSG_TELEM_ERR_TORN;
    }
    /* All checks below operate ONLY on copied header/buffers (zero re-reads from src). */
    if (expected_epoch != 0u && hdr.epoch != expected_epoch) {
        wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
        return (int)WSG_TELEM_ERR_EPOCH;
    }
    if (!wsg_telemetry_seq_is_newer(hdr.seq, last_seq)) {
        return (int)WSG_TELEM_ERR_STALE_SEQ;
    }
    for (i = 0u; i < (uint32_t)WSG_TELEMETRY_MAX_CHANNELS; ++i) {
        if (!wsg_telemetry_float_is_finite(hdr.peak[i]) || hdr.peak[i] < 0.0f ||
            !wsg_telemetry_float_is_finite(hdr.rms[i]) || hdr.rms[i] < 0.0f) {
            wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
            return (int)WSG_TELEM_ERR_NONFINITE;
        }
    }
    if (!wsg_telemetry_float_is_finite(hdr.gr_db) || hdr.gr_db > 0.0f || payload_bad) {
        wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
        return (int)WSG_TELEM_ERR_NONFINITE;
    }
    if (out_rta_db) {
        const uint32_t n = hdr.rta_bins < rta_cap ? hdr.rta_bins : rta_cap;
        for (i = 0u; i < n; ++i) {
            if (!wsg_telemetry_float_is_finite(out_rta_db[i])) {
                wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
                return (int)WSG_TELEM_ERR_NONFINITE;
            }
        }
    }
    if (out_band_gr_db) {
        const uint32_t n = hdr.band_gr_count < band_gr_cap ? hdr.band_gr_count : band_gr_cap;
        for (i = 0u; i < n; ++i) {
            if (!wsg_telemetry_float_is_finite(out_band_gr_db[i]) || out_band_gr_db[i] > 0.0f) {
                wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
                return (int)WSG_TELEM_ERR_NONFINITE;
            }
        }
    }
    if (out_spectral_db) {
        const uint32_t n = hdr.spectral_bins < spectral_cap ? hdr.spectral_bins : spectral_cap;
        for (i = 0u; i < n; ++i) {
            if (!wsg_telemetry_float_is_finite(out_spectral_db[i])) {
                wsg_spectrum_zero_outputs(out_hdr, out_rta_db, rta_cap, out_band_gr_db, band_gr_cap, out_spectral_db, spectral_cap);
                return (int)WSG_TELEM_ERR_NONFINITE;
            }
        }
    }
    *out_hdr = hdr;
    return (int)WSG_TELEM_OK;
}

#ifdef __cplusplus
}
#endif

#endif
