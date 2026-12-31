#pragma once
#include <atomic>
#include <cstdint>
#include <cmath>
#include "native/wsg_meter.h"

namespace sfwp::meter {
template<unsigned Channels> struct Values {
    float peak[Channels]{};
    std::uint32_t clip[Channels]{};
};

// Control-plane state for §5.3.3 (SG-06) DSP -> UI remote telemetry readback
// unpacked from WP_ReadMetersSend / WP_ReadMetersReceive (States tail DMA).
struct RemoteTelemetry {
    bool active = false;
    std::uint32_t expectedEpoch = 0;
    std::uint32_t lastSeq = 0;
    std::uint64_t acceptedFrames = 0;
    std::uint64_t rejectedFrames = 0;
    int lastError = WSG_TELEM_OK;
    std::uint32_t latchedClipMask = 0;
    WsgTelemetryFrame frame{};

    void reset(std::uint32_t nextEpoch = 0) noexcept {
        active = false;
        expectedEpoch = nextEpoch;
        lastSeq = 0;
        acceptedFrames = 0;
        rejectedFrames = 0;
        lastError = WSG_TELEM_OK;
        latchedClipMask = 0;
        frame = {};
    }

    void commitFrame(const WsgTelemetryFrame &accepted) noexcept {
        frame = accepted;
        lastSeq = accepted.seq;
        latchedClipMask |= accepted.clip_mask;
        for (std::uint32_t c = 0; c < accepted.channels && c < WSG_TELEMETRY_MAX_CHANNELS; ++c) {
            if (accepted.peak[c] >= 1.0f) latchedClipMask |= (1u << c);
        }
        active = true;
        ++acceptedFrames;
    }

    int ingest(const void *data, std::size_t bytes) noexcept {
        WsgTelemetryFrame candidate{};
        const int rc = wsg_telemetry_read_checked(data, bytes, expectedEpoch, lastSeq, &candidate);
        lastError = rc;
        if (rc != WSG_TELEM_OK) {
            ++rejectedFrames;
            return rc;
        }
        commitFrame(candidate);
        return WSG_TELEM_OK;
    }

    void clearClip(std::uint32_t ch) noexcept {
        if (ch < WSG_TELEMETRY_MAX_CHANNELS) {
            latchedClipMask &= ~(1u << ch);
            frame.clip_mask &= ~(1u << ch);
        }
    }

    template<unsigned Channels>
    void syncClipResets(const Values<Channels> &current, unsigned activeOutputs) noexcept {
        if (!active) return;
        const unsigned limit = activeOutputs < Channels ? activeOutputs : Channels;
        for (unsigned i = 0; i < limit && i < WSG_TELEMETRY_MAX_CHANNELS; ++i) {
            if (current.clip[i] == 0u && ((latchedClipMask >> i) & 1u) != 0u) {
                clearClip(i);
            }
        }
    }

    template<unsigned Channels>
    void applyTo(Values<Channels> &dst, unsigned activeOutputs) const noexcept {
        if (!active) return;
        const unsigned limit = activeOutputs < Channels ? activeOutputs : Channels;
        const unsigned maxTelemCh = static_cast<unsigned>(WSG_TELEMETRY_MAX_CHANNELS);
        const unsigned srcCh = frame.channels < maxTelemCh ? unsigned(frame.channels) : maxTelemCh;
        for (unsigned i = 0; i < limit; ++i) {
            dst.peak[i] = (i < srcCh) ? frame.peak[i] : 0.0f;
            dst.clip[i] = (i < maxTelemCh && ((latchedClipMask >> i) & 1u)) ? 1u : 0u;
        }
    }
};
}
