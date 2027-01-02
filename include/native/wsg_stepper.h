#pragma once
#ifdef __cplusplus
#include <climits>
#include <cstdint>
#include <type_traits>

namespace wsg {
// Offsets are sample indices, relative to one window epoch. Input is written
// before a slice runs; deadline is the first consumer. Reserve a full quantum
// even for the final slice. A delayed start cannot borrow earlier credit.
constexpr bool fits(unsigned ready, unsigned deadline, unsigned slices,
                    unsigned stride, unsigned first) noexcept {
    // slice() uses a signed index, reserving -1 for samples between slices.
    return slices && slices - 1u <= INT_MAX && stride && ready <= first && first <= deadline &&
           uint64_t(slices) * stride <= deadline - first;
}

template<unsigned Ready, unsigned Deadline, unsigned Slices,
         unsigned Stride = 8, unsigned First = Ready>
struct Stage {
    static_assert(fits(Ready, Deadline, Slices, Stride, First),
                  "causal stage does not fit before its consumer");
    static constexpr unsigned ready_offset = Ready, deadline_offset = Deadline;
    static constexpr unsigned num_slices = Slices, slice_stride = Stride;
    static constexpr unsigned first = First, end = First + Slices * Stride;
    static constexpr int slice(unsigned offset) noexcept {
        return offset >= first && offset < end && (offset-first)%Stride == 0
            ? int((offset-first)/Stride) : -1;
    }
    static constexpr bool aligned_to(unsigned quantum) noexcept {
        return quantum && Stride % quantum == 0 && (First % quantum == 0);
    }
    static constexpr int slice_in_span(unsigned offset, unsigned count) noexcept {
        if (!count || offset >= end) return -1;
        const unsigned rem = offset >= first ? (offset - first) % Stride : 0u;
        const unsigned trig = offset < first ? first : (rem ? offset + (Stride - rem) : offset);
        if (trig < offset || trig - offset >= count || trig >= end) return -1;
        return int((trig - first) / Stride);
    }
};

// Trivial zero-initialized state, independent of host callback boundaries.
// Credit is retained across calls, never granted for a future sample.
template<unsigned Hop = 256, unsigned Quantum = 8>
struct WindowStepper {
    static_assert(Hop && Quantum && Hop % Quantum == 0);
    unsigned phase;
    unsigned normalized_phase() const noexcept { return phase < Hop ? phase : (phase % Hop); }
    unsigned credit() const noexcept { return normalized_phase() % Quantum; }
    unsigned tick() noexcept {
        const unsigned now = normalized_phase();
        phase = (now + 1) % Hop;
        return now;
    }
    // Block adapter: process exactly 'n' samples at the indicated phase
    // before advancing to the next quantum. A partial quantum is not a tick.
    template<class Process>
    void advance(unsigned frames, Process process) noexcept {
        phase = normalized_phase();
        for (unsigned i=0; i<frames;) {
            const unsigned left = Quantum - credit();
            const unsigned n = frames-i < left ? frames-i : left;
            process(i, phase, n);
            phase = (phase+n) % Hop;
            i += n;
        }
    }
    // Quantum-aware block adapter: passes (block_offset, quantum_base_phase,
    // sub_phase, n, quantum_complete) so irregular 1..255 block boundaries
    // never fire slices early on partial quanta or skip completed quanta.
    template<class Process>
    void advance_quanta(unsigned frames, Process process) noexcept {
        phase = normalized_phase();
        for (unsigned i = 0; i < frames;) {
            const unsigned cr = credit();
            const unsigned qbase = phase - cr;
            const unsigned left = Quantum - cr;
            const unsigned n = frames - i < left ? frames - i : left;
            const bool complete = (cr + n == Quantum);
            process(i, qbase, phase, n, complete);
            phase = (phase + n) % Hop;
            i += n;
        }
    }
};
static_assert(std::is_trivial<WindowStepper<>>::value && std::is_standard_layout<WindowStepper<>>::value,
              "WindowStepper must remain trivial POD for SFWP_BLOCK_EFFECT States");
} // namespace wsg
#else
#include <stdint.h>
#include <stddef.h>

typedef struct WsgWindowStepper {
    uint32_t phase;
} WsgWindowStepper;

static inline void wsg_stepper_init(WsgWindowStepper *s) {
    if (s) s->phase = 0u;
}
static inline uint32_t wsg_stepper_tick(WsgWindowStepper *s, uint32_t hop) {
    uint32_t now;
    if (!s || !hop) return 0u;
    now = s->phase < hop ? s->phase : (s->phase % hop);
    s->phase = (now + 1u) % hop;
    return now;
}
#endif
