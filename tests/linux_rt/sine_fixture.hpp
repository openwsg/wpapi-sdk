#ifndef OPENWSG_SINE_FIXTURE_HPP
#define OPENWSG_SINE_FIXTURE_HPP

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sine_fixture {

// Measure the whole render, including steady dry slopes and BOTH switches.
// The nominal switch phase reproduces the reported hard-switch transient.
// Shifting both edges through one period checks every discrete switch phase.
inline void measure(int rate, double peak, double wet_degrees, int bypass_at) {
    constexpr int frames = 900;
    constexpr int bypass_length = 288;
    constexpr int fade = 128;
    constexpr double pi = 3.14159265358979323846;
    const int period = rate / 1000;
    const double wet_scale = peak * std::pow(10.0, -15.0 / 20.0);
    double hard_nominal = 0.0, smooth_nominal = 0.0;
    double hard_worst = 0.0, smooth_worst = 0.0;

    for (int offset = 0; offset < period; ++offset) {
        WsgBypassLine hard{}, smooth{};
        CHECK(wsg_bypass_line_init(&hard, 1, 0, nullptr, 0));
        CHECK(wsg_bypass_line_init_smooth(&smooth, 1, 0, nullptr, 0, fade));
        const int start = bypass_at + offset;
        const int end = start + bypass_length;
        double hard_step = 0.0, smooth_step = 0.0;
        float prev_hard = 0.0f, prev_smooth = 0.0f;
        for (int n = 0; n < frames; ++n) {
            const double angle = 2.0 * pi * (n % period) / period;
            const float dry = static_cast<float>(peak * std::sin(angle));
            const float wet = static_cast<float>(wet_scale * std::sin(angle + wet_degrees * pi / 180.0));
            const bool bypass = n >= start && n < end;
            float h = 0.0f, s = 0.0f;
            wsg_bypass_line_step(&hard, &dry, 0, bypass, 1, &wet, &h);
            wsg_bypass_line_step(&smooth, &dry, 0, bypass, 1, &wet, &s);
            CHECK(h == (bypass ? dry : wet));
            CHECK(std::isfinite(s));
            // A stuck or muted ramp could otherwise pass a maximum-step bound.
            if ((n >= fade && n < start) || (n >= start + fade && n < end) || n >= end + fade)
                CHECK(std::abs(s - h) < 1e-6f);
            if (n > 0) {
                hard_step = std::max(hard_step, std::abs(double(h) - prev_hard));
                smooth_step = std::max(smooth_step, std::abs(double(s) - prev_smooth));
            }
            prev_hard = h;
            prev_smooth = s;
        }
        if (offset == 0) {
            hard_nominal = hard_step;
            smooth_nominal = smooth_step;
        }
        hard_worst = std::max(hard_worst, hard_step);
        smooth_worst = std::max(smooth_worst, smooth_step);
    }
    CHECK(std::abs(hard_nominal - 0.1521) < 0.00005);
    CHECK(smooth_worst <= 0.068);
    std::printf("\"%d\":{\"tone_hz\":1000,\"input_peak\":%.9g,\"dry_gain_db\":0,"
                "\"wet_gain_db\":-15,\"wet_phase_deg\":%.9g,\"frames\":%d,"
                "\"bypass_start\":%d,\"bypass_end_exclusive\":%d,\"xfade_frames\":%d,"
                "\"hard_max_step\":%.10g,\"hard_dbfs\":%.9g,\"smooth_max_step\":%.10g,"
                "\"phase_sweep_count\":%d,\"phase_sweep_max_step\":%.10g,"
                "\"hard_phase_sweep_max_step\":%.10g}",
                rate, peak, wet_degrees, frames, bypass_at, bypass_at + bypass_length, fade,
                hard_nominal, 20.0 * std::log10(hard_nominal), smooth_nominal,
                period, smooth_worst, hard_worst);
}

}  // namespace sine_fixture

inline void test_sine_fixture() {
    std::printf("{");
    sine_fixture::measure(96000, 1.0, 6.5, 291);
    std::printf(",");
    // At 48 kHz even an unmodified full-scale 1 kHz sine steps by 0.130526.
    // Keep unity dry gain and use half-scale input for the same slope budget.
    sine_fixture::measure(48000, 0.5, -102.4, 289);
    std::printf("}");
}

#endif
