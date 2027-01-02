#include "native/wsg_bypass.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    std::exit(1); \
} } while (0)

#include "sine_fixture.hpp"
#include "causal_fixture.hpp"
#include "controller_fixture.hpp"

static uint32_t bits(float x) {
    uint32_t u;
    std::memcpy(&u, &x, sizeof u);
    return u;
}

static float sample(uint32_t u) {
    float x;
    std::memcpy(&x, &u, sizeof x);
    return x;
}

static void sanitize() {
    // Exercise the compiled operation even under -ffast-math.
    float (*volatile clean)(float) = wsg_bypass_sanitize_finite;
    CHECK(bits(clean(1e-41f)) == 0 && bits(clean(-1e-41f)) == 0);
    for (uint32_t sign : {0u, 0x80000000u}) {
        for (uint32_t mant = 0; mant <= 0x7fffffu; ++mant) {
            CHECK(bits(clean(sample(sign | mant))) == 0);
            CHECK(bits(clean(sample(sign | 0x7f800000u | mant))) == 0);
        }
        for (uint32_t exp = 1; exp < 255; ++exp) {
            for (uint32_t m : {0u, 1u, 0x400000u, 0x7fffffu}) {
                const auto raw = sign | (exp << 23) | m;
                CHECK(bits(clean(sample(raw))) == raw);
            }
        }
    }
    CHECK(wsg_bypass_float_is_finite(sample(1)));
    CHECK(!wsg_bypass_float_is_finite(sample(0xff800000u)));
    CHECK(!wsg_bypass_float_is_finite(sample(0x7fa00000u)));
}

static void legacy() {
    CHECK(!std::strcmp(wsg_bypass_status_text(WSG_BYPASS_NONE), "Active"));
    CHECK(!std::strcmp(wsg_bypass_status_text(WSG_BYPASS_USER), "Bypassed"));
    CHECK(!std::strcmp(wsg_bypass_status_text(WSG_BYPASS_MUTED), "Muted"));
    CHECK(!std::strcmp(wsg_bypass_status_text(WSG_BYPASS_COMPUTE_UNAVAILABLE), "算力不可用 · 已旁通"));
    CHECK(wsg_coeff_is_fresh(1, 1, 7, 7, 1, UINT32_MAX, 2));
    CHECK(!wsg_coeff_is_fresh(1, 1, 7, 7, 1, UINT32_MAX, 1));
    CHECK(!wsg_coeff_is_fresh(1, 1, 7, 8, 1, 1, 1));
    CHECK(!wsg_coeff_is_fresh(0, 1, 7, 7, 1, 1, 1));
    WsgBypassSummary sum{};
    WsgBypassLine line{};
    CHECK(wsg_bypass_line_init_ex(&line, 1, 0, nullptr, 0, 0, 0));
    const float dry = -0.75f, wet = 0.25f;
    for (int mask = 0; mask < 8; ++mask) {
        const int mute = mask & 1, bypass = mask & 2, valid = mask & 4;
        const auto expected = mute ? WSG_BYPASS_MUTED : bypass ? WSG_BYPASS_USER :
                              valid ? WSG_BYPASS_NONE : WSG_BYPASS_COMPUTE_UNAVAILABLE;
        WsgBypassReason reason;
        const float y = wsg_bypass_select_sample_d0(mute, bypass, valid, dry, wet, &reason);
        CHECK(reason == expected && y == (mute ? 0.0f : bypass || !valid ? dry : wet));
        float out;
        CHECK(wsg_bypass_line_step(&line, &dry, mute, bypass, valid, &wet, &out) == expected);
        CHECK(bits(out) == bits(y));
        wsg_bypass_note_block(&sum, reason);
    }
    CHECK(sum.wet_blocks == 1 && sum.auto_bypass_blocks == 1 &&
          sum.user_bypass_blocks == 2 && sum.muted_blocks == 4);
    sum.muted_blocks = UINT32_MAX;
    wsg_bypass_note_block(&sum, WSG_BYPASS_MUTED);
    CHECK(sum.muted_blocks == UINT32_MAX && sum.last_reason == WSG_BYPASS_MUTED);
    float ring[8];
    CHECK(!wsg_bypass_line_init(&line, 0, 0, nullptr, 0));
    CHECK(!wsg_bypass_line_init(&line, 3, 0, nullptr, 0));
    CHECK(!wsg_bypass_line_init(&line, 1, 3, nullptr, 8));
    CHECK(!wsg_bypass_line_init(&line, 1, 3, ring, 5));
    CHECK(!wsg_bypass_line_init(&line, 1, 8, ring, 8));
}

static float stereo() {
    float worst = 0.0f;
    for (unsigned k : {1u, 7u, 32u, 64u, 127u, 128u, 256u}) {
        WsgBypassLine line{};
        CHECK(wsg_bypass_line_init_smooth(&line, 2, 0, nullptr, 0, k));
        CHECK(wsg_bypass_line_tail_margin(&line) == 0);
        const float dry[] = {0, 0}, wet[] = {1, -0.5f};
        float y[2];
        wsg_bypass_line_step(&line, dry, 0, 0, 1, wet, y);
        for (unsigned i = 1; i <= k * 2; ++i) {
            const bool bypass = i <= k;
            const float expected = float(bypass ? k - i : i - k) / k;
            wsg_bypass_line_step(&line, dry, 0, bypass, 1, wet, y);
            worst = std::max(worst, std::abs(y[0] - y[1] / wet[1]));
            CHECK(y[0] == line.ramp.wet_gain && std::abs(y[0] - expected) <= 1.2e-7f);
            CHECK(y[0] >= 0 && y[0] <= 1 && std::abs(line.ramp.dry_gain + y[0] - 1) < 1.2e-7f);
        }
        CHECK(line.user_bypass_frames == k && line.wet_frames == k + 1);
    }
    CHECK(worst == 0.0f);
    return worst;
}

// A short tail must not move the deadline. Include no tail and the full K.
static void truncated_tail() {
    constexpr unsigned k = 128;
    const float x = -0.25f, wet = 0.75f;
    for (auto action : {WSG_FAULT_ACTION_MUTE, WSG_FAULT_ACTION_BYPASS_DRY}) {
        const float target = action == WSG_FAULT_ACTION_MUTE ? 0 : x;
        for (unsigned available = 0; available <= k; ++available) {
            WsgBypassLine line{};
            CHECK(wsg_bypass_line_init_smooth(&line, 1, 0, nullptr, 0, k));
            float y;
            wsg_bypass_line_step(&line, &x, 0, 0, 1, &wet, &y);
            for (unsigned i = 0; i < k; ++i) {
                wsg_bypass_line_step_action(&line, &x, 0, 0, action, i < available ? &wet : nullptr, &y);
                CHECK(std::abs(y - (wet + (target - wet) * (i + 1) / k)) < 2e-7f);
            }
            CHECK(bits(y) == bits(target) && !line.ramp.remaining);
        }
    }
}

static void frozen_bank() {
    WsgFaultController ctrl{};
    WsgBypassLine line{};
    constexpr unsigned k = 32;
    CHECK(wsg_fault_controller_init(&ctrl, WSG_FAULT_HOLD_SAFE_COEFFS, 48000));
    CHECK(wsg_bypass_line_init_smooth(&line, 1, 0, nullptr, 0, k));
    float gain = 1;
    auto hop = [&](unsigned session, bool valid, int bypass, int mute,
                   WsgFaultAction action, WsgBypassReason reason,
                   float start_gain, float end_gain) {
        const auto a = wsg_fault_controller_hop(&ctrl, 1, session, line.cursor, valid);
        CHECK(a == action);
        if (a == WSG_FAULT_ACTION_WET) gain = 0.25f;
        for (unsigned i = 1; i <= k; ++i) {
            const float x[] = {float(int(line.cursor % 61) - 30) / 32, 0};
            const float wet[] = {x[0] * gain, 0};  // keep filtering NEW audio
            float y[] = {99, 99};
            CHECK(wsg_bypass_line_step_action(&line, x, mute, bypass, a,
                      ctrl.armed ? wet : nullptr, y) == reason);
            CHECK(y[0] == x[0] * (start_gain + (end_gain - start_gain) * i / k));
            CHECK(y[1] == 99);
        }
    };
    constexpr auto held = WSG_FAULT_ACTION_HOLD_WET;
    hop(0, false, 0, 0, WSG_FAULT_ACTION_BYPASS_DRY, WSG_BYPASS_COMPUTE_UNAVAILABLE, 1, 1);
    CHECK(!ctrl.armed);
    hop(7, true, 0, 0, WSG_FAULT_ACTION_WET, WSG_BYPASS_NONE, 1, .25f);
    CHECK(ctrl.armed);
    hop(7, false, 0, 0, held, WSG_BYPASS_NONE, .25f, .25f);
    for (int i = 0; i < 1600; ++i)
        hop(0, false, 0, 0, held, WSG_BYPASS_NONE, .25f, .25f);
    hop(8, false, 1, 0, held, WSG_BYPASS_USER, .25f, 1);
    hop(8, false, 1, 1, held, WSG_BYPASS_MUTED, 1, 0);
    hop(8, false, 0, 0, held, WSG_BYPASS_NONE, 0, .25f);
    CHECK(ctrl.armed && !ctrl.flap_locked);
    float x[] = {1, 0}, out[] = {0, 99};
    for (unsigned i = 0; i < k; ++i) {
        CHECK(wsg_bypass_line_step_action(&line, x, 0, 0, held, nullptr, out) == WSG_BYPASS_MUTED);
    }
    CHECK(bits(out[0]) == 0 && out[1] == 99);
    CHECK(wsg_fault_controller_hop(&ctrl, 2, 8, line.cursor, 0) == WSG_FAULT_ACTION_BYPASS_DRY);
    CHECK(!ctrl.armed);
}

static void mute_and_retarget() {
    WsgFaultController ctrl{};
    WsgBypassLine line{};
    CHECK(wsg_fault_controller_init(&ctrl, WSG_FAULT_MUTE_SMOOTH, 48000));
    CHECK(wsg_bypass_line_init_smooth(&line, 1, 0, nullptr, 0, 64));
    const float dry = -1, wet = .5f;
    float y;
    auto action = wsg_fault_controller_hop(&ctrl, 3, 2, 0, 1);
    CHECK(action == WSG_FAULT_ACTION_WET);
    wsg_bypass_line_step_action(&line, &dry, 0, 0, action, &wet, &y);
    action = wsg_fault_controller_hop(&ctrl, 3, 2, 1, 0);
    CHECK(action == WSG_FAULT_ACTION_MUTE);
    for (unsigned i = 1; i <= 64; ++i) {
        CHECK(wsg_bypass_line_step_action(&line, &dry, 0, 1, action, &wet, &y) == WSG_BYPASS_MUTED);
        CHECK(line.ramp.dry_gain == 0 && y == wet * (64 - i) / 64);
    }
    CHECK(bits(y) == 0);
    CHECK(wsg_bypass_line_init_ex(&line, 1, 0, nullptr, 0, 4, 1));
    auto render = [&](int mute, int bypass, int valid) {
        wsg_bypass_line_step(&line, &dry, mute, bypass, valid, &wet, &y);
        return y;
    };
    CHECK(render(0, 0, 1) == wet);
    CHECK(render(0, 1, 1) == .125f);
    CHECK(render(0, 0, 1) == .21875f); // 3/4 -> 13/16 wet
    CHECK(bits(render(1, 1, 1)) == 0);
    CHECK(render(0, 0, 1) == .125f);
    CHECK(render(0, 0, 0) == -.15625f); // unavailable during release
    CHECK(render(0, 0, 1) == .0078125f); // keep decaying residual on reversal
    CHECK(render(1, 1, 0) == 0);
    CHECK(render(0, 1, 1) == -.25f);
    CHECK(render(0, 0, 0) == -.5f); // no restart between dry reasons
}

static void corrupt_lane() {
    const float dry[] = {1, -0.5f}, wet[] = {-0.5f, 0.25f};
    const float broken[] = {0.875f, sample(0x7fc00001u)};
    for (auto action : {WSG_FAULT_ACTION_WET, WSG_FAULT_ACTION_HOLD_WET}) {
        WsgBypassLine line{};
        CHECK(wsg_bypass_line_init_smooth(&line, 2, 0, nullptr, 0, 4));
        float y[2];
        wsg_bypass_line_step_action(&line, dry, 0, 0, action, wet, y);
        const bool hold = action == WSG_FAULT_ACTION_HOLD_WET;
        for (unsigned i = 1; i <= 4; ++i) {
            const auto reason = wsg_bypass_line_step_action(&line, dry, 0, 0, action, broken, y);
            CHECK(reason == (hold ? WSG_BYPASS_MUTED : WSG_BYPASS_COMPUTE_UNAVAILABLE));
            for (unsigned c = 0; c < 2; ++c) {
                const float target = hold ? 0 : dry[c];
                CHECK(y[c] == wet[c] + (target - wet[c]) * i / 4);
            }
        }
    }
}

static void interrupted_recovery_and_64bit_rate() {
    // 1. Subnormal wet sample in non-smooth wsg_bypass_select_frame must flush to +0.0f.
    const float dry0 = 0.5f, sub_wet = sample(1u);
    float out0 = 1.0f;
    CHECK(wsg_bypass_select_frame(1, 0, 0, 1, &dry0, &sub_wet, &out0) == WSG_BYPASS_NONE);
    CHECK(bits(out0) == 0u);

    // 2. BYPASS_DRY -> WET fade-in interrupted mid-ramp by missing wet (wet == NULL):
    // live dry_gain must continue monotonically from 0.5 -> 1.0 without collapsing to 1/k.
    constexpr unsigned k = 64;
    WsgBypassLine line{};
    CHECK(wsg_bypass_line_init_smooth(&line, 1, 0, nullptr, 0, k));
    float y = 0.0f;
    const float s0 = 0.8f;
    wsg_bypass_line_step_action(&line, &s0, 0, 0, WSG_FAULT_ACTION_BYPASS_DRY, nullptr, &y);
    CHECK(line.ramp.dry_gain == 1.0f && line.ramp.wet_gain == 0.0f);
    for (unsigned i = 0; i < k / 2; ++i) {
        const float x = std::sin(0.13f * float(i + 1));
        const float w = 0.5f * x;
        wsg_bypass_line_step_action(&line, &x, 0, 0, WSG_FAULT_ACTION_WET, &w, &y);
    }
    CHECK(std::abs(line.ramp.dry_gain - 0.5f) < 1e-6f);
    float prev_dry_gain = line.ramp.dry_gain;
    for (unsigned i = 0; i < k; ++i) {
        const float x = std::sin(0.13f * float(k / 2 + i + 1));
        wsg_bypass_line_step_action(&line, &x, 0, 0, WSG_FAULT_ACTION_BYPASS_DRY, nullptr, &y);
        CHECK(line.ramp.dry_gain > prev_dry_gain || std::abs(line.ramp.dry_gain - 1.0f) < 1e-6f);
        prev_dry_gain = line.ramp.dry_gain;
    }
    CHECK(line.ramp.dry_gain == 1.0f && line.ramp.wet_gain == 0.0f);

    // 3. 64-bit Pure-SHM v3 session_id with low 32 bits == 0 + dynamic sample-rate switch.
    WsgFaultController ctrl{};
    CHECK(wsg_fault_controller_init(&ctrl, WSG_FAULT_BYPASS_DRY, 48000));
    const uint64_t sid_low_zero = UINT64_C(1) << 32;
    const uint64_t epoch64 = (UINT64_C(4242) << 32) | 7u;
    CHECK(wsg_fault_controller_hop_at_rate(&ctrl, 96000, epoch64, sid_low_zero, 0, 1) == WSG_FAULT_ACTION_BYPASS_DRY);
    CHECK(wsg_fault_controller_hop_at_rate(&ctrl, 96000, epoch64, sid_low_zero, 192, 1) == WSG_FAULT_ACTION_WET);
    CHECK(ctrl.sample_rate == 96000u && ctrl.armed == 1u && ctrl.session_id == sid_low_zero);
    CHECK(wsg_coeff_is_fresh64(1, 1, sid_low_zero, sid_low_zero, 10, 9, 2) == 1);

    float ring96[512];
    CHECK(wsg_bypass_line_reconfigure(&line, 256, ring96, 512, 32) == 1);
    CHECK(line.delay_samples == 256u && line.ramp.xfade_frames == 32u && line.cursor == 0u);
}

int main() {
    sanitize();
    legacy();
    test_controller_fixture();
    test_causal_fixture();
    frozen_bank();
    truncated_tail();
    mute_and_retarget();
    corrupt_lane();
    interrupted_recovery_and_64bit_rate();
    std::printf("{\"stereo_gain_error\":%.9g,\"sine\":", stereo());
    test_sine_fixture();
    std::puts("}");
}
