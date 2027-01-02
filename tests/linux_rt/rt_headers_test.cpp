#define SF_DSP_ONLY
#include "sfwp/block_native.hpp"
#include "native/wsg_backend_route.h"
#include "native/wsg_compute_abi.h"
#include "native/wsg_compute_telemetry.h"
#include "native/wsg_stepper.h"
#include <cstdio>
#include <cstdlib>
#include <limits>

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); std::abort(); \
} } while (0)

struct Effect {
    inline static constexpr SfParam gain{"Gain", "", 0, 1, 1, .1, -1};
    inline static constexpr SfDescriptor descriptor{"Guard", "", "", "", 1, 0, &gain, nullptr};
    static constexpr unsigned latency = 0;
    unsigned calls;
    sfwp::block::Result process(sfwp::block::Block &b) noexcept {
        CHECK((_mm_getcsr() & 0x8040) == 0x8040);
        _mm_setcsr(_mm_getcsr() | 0x21); // Both success and failure must restore sticky flags.
        ++calls;
        for (unsigned i = 0; i < b.frames; ++i) {
            b.out.write(0, i, .5f);
            if (!b.coefficients[0]) return sfwp::block::Result::cancelled;
            b.out.write(1, i, .25f);
        }
        return sfwp::block::Result::ok;
    }
};
SF_BLOCK_KERNEL(render, 1, 0, 2, 96000)

static void test_kernel() {
    const uint32_t host = _mm_getcsr();
    const uint32_t initial = (host & ~0x807fu) | 0x2000u;
    _mm_setcsr(initial);
    float input[4]{}, left[4]{};
    int16_t right[8]{};
    SfChannel in{input, 1, 1, {}}, out[]{{left, 1, 1, {}}, {right, 2, WSG_PCM16, {}}};
    SfParams p{48000, 1, 0, 0, {1}};
    Effect effect{};
    render(&in, 1, 4, out, 2, nullptr, &p, &effect, nullptr, nullptr);
    CHECK(_mm_getcsr() == initial && effect.calls == 1 && left[3] == .5f && right[6] == 8192);
    // Direct callers also need validation before splitting a sidechain.
    using namespace sfwp::block;
    auto invokeRaw = [&](const SfChannel *src, uint32_t main, uint32_t side, const SfParams *params) {
        return invoke<Effect>(src, 1, 4, out, 2, params, &effect, main, side, 2,
                              Origin::local, nullptr, nullptr, nullptr, 96000);
    };
    alignas(SfParams) unsigned char storage[sizeof(SfParams) + 1]{};
    CHECK(invokeRaw(&in, 1, 0, reinterpret_cast<SfParams *>(storage + 1)) == Result::invalid);
    CHECK(invokeRaw(&in, UINT32_MAX, 2, &p) == Result::invalid);
    CHECK(invokeRaw(nullptr, 1, 0, &p) == Result::disconnected && effect.calls == 1);
    // The child ABI carries Coefs as bytes; the kernel must align them before invoke.
    std::memcpy(storage + 1, &p, sizeof(p));
    Effect packed{};
    left[3] = 0;
    render(&in, 1, 4, out, 2, nullptr, storage + 1, &packed, nullptr, nullptr);
    CHECK(_mm_getcsr() == initial && packed.calls == 1 && left[3] == .5f);
    for (int fault = 0; fault < 10; ++fault) {
        std::fill_n(left, 4, 9.f);
        std::fill_n(right, 8, 9);
        SfParams packet = p;
        if (fault == 0) packet.values[0] = 0; // partial write then cancelled
        if (fault == 1) packet.values[0] = std::numeric_limits<float>::quiet_NaN();
        if (fault == 2) packet.values[0] = 1.01f;
        if (fault == 3) packet.rate = 1;
        if (fault == 4) out[0].data = nullptr;
        if (fault == 9) out[0] = {left, INT32_MAX, WSG_FLOAT32, {}};
        render(fault == 5 ? nullptr : &in, fault == 6 ? INT64_MAX : 1, 4, out, 2,
               nullptr, fault == 7 ? nullptr : &packet, fault == 8 ? nullptr : &effect, nullptr, nullptr);
        CHECK(_mm_getcsr() == initial && effect.calls == 2);
        for (int i = 0; i < 4; ++i) {
            CHECK(left[i] == (fault == 4 || fault == 9 ? 9.f : 0.f));
            CHECK(right[2 * i] == 0 && right[2 * i + 1] == 9);
        }
        out[0] = {left, 1, 1, {}};
    }
    _mm_setcsr(host);
}

static void test_cache() {
    float x = 1, y = 0, coef = .5f;
    SfChannel in{&x, 1, 4, {}}, out{&y, 1, 4, {}};
    WsgRtBlock b{&in, &out, 1, 1, 1, 48000, sizeof(coef), &coef};
    WsgCoefCache cache{};
    WsgRtPolicy policy{48000, 1, 0,
        [](uint32_t, float v, uint32_t) -> int { return v >= 0 && v <= 1; },
        [](const WsgRtBlock *block, void *) {
            *static_cast<float *>(block->out->data) = block->coefs[0];
            return 1;
        }};
    CHECK(wsg_rt_guard(&b, &policy, &cache, nullptr, nullptr) && y == .5f);
    coef = 2; // Same address, different packet.
    CHECK(!wsg_rt_guard(&b, &policy, &cache, nullptr, nullptr) && y == 0);
    CHECK(!wsg_sanitize_float(std::numeric_limits<float>::denorm_min()));
    CHECK(!wsg_sanitize_float(std::numeric_limits<float>::infinity()));

    // Verify wsg_fp_guard_enter masks all 6 SIMD FP exception traps (0x1F80) and
    // wsg_outputs_finite flushes subnormals in output lanes before restoring MXCSR.
    const uint32_t orig_csr = _mm_getcsr();
    const uint32_t unmasked_csr = orig_csr & ~0x1F80u;
    _mm_setcsr(unmasked_csr);
    const uint32_t entered = wsg_fp_guard_enter();
    CHECK((_mm_getcsr() & 0x9FC0u) == 0x9FC0u);
    wsg_fp_guard_leave(entered);
    CHECK(_mm_getcsr() == unmasked_csr);
    _mm_setcsr(orig_csr);

    WsgRtPolicy sub_policy{48000, 1, 0,
        [](uint32_t, float v, uint32_t) -> int { return v >= 0 && v <= 1; },
        [](const WsgRtBlock *block, void *) {
            float *dst = static_cast<float *>(block->out->data);
            const uint32_t denorm_bits = 1u;
            std::memcpy(dst, &denorm_bits, sizeof(denorm_bits));
            return 1;
        }};
    coef = 0.5f;
    uint32_t out_bits = 1u;
    CHECK(wsg_rt_guard(&b, &sub_policy, &cache, nullptr, nullptr));
    std::memcpy(&out_bits, &y, sizeof(out_bits));
    CHECK(out_bits == 0u);
}

static void test_window() {
    using Stage = wsg::Stage<8, 32, 3>;
    static_assert(!wsg::fits(8, 32, 3, 8, 9));
    static_assert(!wsg::fits(0, UINT_MAX, unsigned(INT_MAX) + 2, 1, 0));
    static_assert(!wsg::fits(0, UINT_MAX, 0x10000, 0x10000, 0));
    using Last = wsg::Stage<UINT_MAX - 8, UINT_MAX, 1>;
    static_assert(Last::slice(UINT_MAX - 8) == 0 && Last::slice(UINT_MAX) == -1);
    wsg::WindowStepper<32> window{};
    unsigned slices = 0, cursor = 0;
    for (unsigned frames : {3, 7, 23, 31}) {
        window.advance(frames, [&](unsigned, unsigned phase, unsigned n) {
            CHECK(phase == cursor % 32 && n && phase % 8 + n <= 8);
            if (int slice = Stage::slice(phase); slice >= 0) {
                CHECK(cursor == (slices / 3) * 32 + 8 * (1 + slices % 3));
                ++slices;
            }
            cursor += n;
        });
    }
    CHECK(slices == 6 && cursor == 64 && window.phase == 0);

    // Cross an epoch with a partial quantum at the end of the unsigned range.
    wsg::WindowStepper<UINT_MAX, 5> blocks{UINT_MAX - 2}, samples = blocks;
    unsigned processed = 0;
    for (unsigned frames : {0, 1, 8, 3}) {
        const unsigned start = processed;
        blocks.advance(frames, [&](unsigned offset, unsigned phase, unsigned n) {
            CHECK(start + offset == processed && n && phase % 5 + n <= 5);
            for (unsigned i = 0; i < n; ++i) CHECK(samples.tick() == phase + i);
            processed += n;
        });
        CHECK(processed == start + frames && samples.phase == blocks.phase);
    }
    CHECK(blocks.phase == 10 && blocks.credit() == 0);

    // Trivial zero-init POD + advance_quanta across irregular 1..255 block jumps.
    static_assert(std::is_trivial<wsg::WindowStepper<256, 8>>::value, "WindowStepper must be trivial");
    wsg::WindowStepper<256, 8> qstepper{};
    CHECK(qstepper.phase == 0);
    using QStage = wsg::Stage<0, 256, 32, 8>;
    static_assert(QStage::aligned_to(8));
    unsigned fired = 0;
    unsigned expected_slice = 0;
    for (unsigned blk : {1u, 3u, 4u, 7u, 19u, 31u, 64u, 127u, 255u, 1u}) {
        qstepper.advance_quanta(blk, [&](unsigned, unsigned qbase, unsigned sub, unsigned n, bool complete) {
            CHECK(QStage::slice_in_span(sub, n) == ((sub == qbase) ? int(qbase / 8) : -1));
            if (complete) {
                const int sl = QStage::slice(qbase);
                CHECK(sl == int(expected_slice));
                expected_slice = (expected_slice + 1u) % 32u;
                ++fired;
            }
        });
    }
    CHECK(fired == 64u && qstepper.phase == 0u);
}

static void test_companion() {
    uint32_t words[66]{};
    auto *meter = words + wsg_telemetry_tail_offset_words(66);
    CHECK(wsg_compute_offset_words(66) == 0 && wsg_compute_offset_words(65) == -1);
    const auto flags = wsg_telemetry_pack_bypass_flags(0, 2, 54321);
    wsg_telemetry_write(meter, 1, 11, flags, 0, nullptr, nullptr, 0, 0, 0, nullptr);
    WsgTelemetryFrame original{};
    CHECK(wsg_telemetry_read_checked(meter, 200, 11, 0, &original) == WSG_TELEM_OK);
    WsgComputeTelemetryV1 frame{}, readback{};
    frame.epoch = 11;
    frame.topology = 4;
    wsg_compute_publish(words, &frame);
    CHECK(wsg_compute_read(words, 64, 11, 0, &readback) == WSG_TELEM_OK);
    CHECK(wsg_compute_read(words, 64, 11, readback.seq, &readback) == WSG_TELEM_ERR_STALE_SEQ);
    CHECK(wsg_telemetry_unpack_auto_bypass_blocks(original.flags) == 54321);
    CHECK(!memcmp(meter, &original, 200));
}

int main() {
    test_kernel();
    test_cache();
    test_window();
    test_companion();
}
