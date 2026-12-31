#pragma once
#ifdef __cplusplus
#include <climits>
#include <cstdint>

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
};

// Trivial zero-initialized state, independent of host callback boundaries.
// Credit is retained across calls, never granted for a future sample.
template<unsigned Hop = 256, unsigned Quantum = 8>
struct WindowStepper {
    static_assert(Hop && Quantum && Hop % Quantum == 0);
    unsigned phase;
    unsigned credit() const noexcept { return phase % Quantum; }
    unsigned tick() noexcept {
        const unsigned now = phase;
        phase = (phase + 1) % Hop;
        return now;
    }
    // Block adapter: process exactly 'n' samples at the indicated phase
    // before advancing to the next quantum. A partial quantum is not a tick.
    template<class Process>
    void advance(unsigned frames, Process process) noexcept {
        for (unsigned i=0; i<frames;) {
            const unsigned left = Quantum - credit();
            const unsigned n = frames-i < left ? frames-i : left;
            process(i, phase, n);
            phase = (phase+n) % Hop;
            i += n;
        }
    }
};
} // namespace wsg
#else
#include <stdint.h>
#include <stddef.h>
#endif
