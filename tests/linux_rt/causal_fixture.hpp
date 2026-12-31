#ifndef OPENWSG_CAUSAL_FIXTURE_HPP
#define OPENWSG_CAUSAL_FIXTURE_HPP

inline void test_causal_fixture() {
    constexpr unsigned delay = 192, hop = 32, margin = 32, capacity = 256;
    constexpr unsigned first_missing = 768, decision = first_missing - margin;
    constexpr unsigned isolated = 928, recovery = 1152, frames = 7 * capacity;
    float ring[2 * capacity];
    WsgBypassLine line{};
    WsgFaultController ctrl{};
    CHECK(wsg_bypass_line_init_smooth(&line, 2, delay, ring, capacity, margin));
    CHECK(wsg_bypass_line_tail_margin(&line) == margin);
    CHECK(wsg_fault_controller_init(&ctrl, WSG_FAULT_BYPASS_DRY, 48000));

    // At each deadline we learn whether the NEXT hop is committed. A lone
    // good hop in the middle of the outage must not open the wet path.
    const auto committed = [](unsigned output_index) {
        return output_index >= delay &&
               (output_index < first_missing || output_index >= recovery ||
                (output_index >= isolated && output_index < isolated + hop));
    };
    // Distinct, exactly representable lane values. Reconstruct the reference
    // from the source index, independently of the ring and its wrap point.
    const auto source = [](unsigned n, unsigned lane) {
        const unsigned tag = lane ? (n * 19 + 61) % 2048 : (n * 31 + 7) % 2048;
        return static_cast<float>(tag + 1) * (lane ? -1.0f : 1.0f) / 4096.0f;
    };
    WsgFaultAction action = WSG_FAULT_ACTION_BYPASS_DRY;
    for (unsigned n = 0; n < frames; ++n) {
        if (n >= delay - margin && n % hop == 0) {
            action = wsg_fault_controller_hop(&ctrl, 1, 7, n, committed(n + margin));
            if (n == isolated - margin || n == recovery - margin) {
                CHECK(ctrl.valid_hops == 1);
                CHECK(action == WSG_FAULT_ACTION_BYPASS_DRY);
            }
            if (n == recovery) CHECK(ctrl.valid_hops == 2);
        }
        const bool dry_target = n >= decision && n < recovery;
        if (n >= delay)
            CHECK(action == (dry_target ? WSG_FAULT_ACTION_BYPASS_DRY : WSG_FAULT_ACTION_WET));

        float in_out[2] = {source(n, 0), source(n, 1)};
        float dry[2]{}, wet[2]{};
        if (n >= delay) {
            for (unsigned c = 0; c < 2; ++c) {
                dry[c] = source(n - delay, c);
                wet[c] = -0.5f * dry[c] + (c ? 0.125f : -0.125f);
            }
        }
        const auto reason = wsg_bypass_line_step_action(
            &line, in_out, 0, 0, action, committed(n) ? wet : nullptr, in_out);
        CHECK(reason == (dry_target ? WSG_BYPASS_COMPUTE_UNAVAILABLE : WSG_BYPASS_NONE));
        if (n < delay) {
            CHECK(in_out[0] == 0.0f && in_out[1] == 0.0f);
            continue;
        }
        float g = dry_target ? 0.0f : 1.0f;
        if (n >= decision && n < first_missing)
            g = static_cast<float>(first_missing - n - 1) / margin;
        if (n >= recovery && n < recovery + margin)
            g = static_cast<float>(n - recovery + 1) / margin;
        CHECK(line.ramp.wet_gain == g);
        for (unsigned c = 0; c < 2; ++c)
            CHECK(in_out[c] == (1.0f - g) * dry[c] + g * wet[c]);
    }
    CHECK(ctrl.fault_count == 2 && !ctrl.flap_locked);
    CHECK(line.cursor == frames && line.prefill_frames == delay);
    CHECK(line.auto_bypass_frames == recovery - decision);
    CHECK(line.wet_frames == frames - delay - (recovery - decision));

    // Reset clears history and interpolation, but preserves lifetime counts.
    wsg_bypass_line_reset(&line);
    CHECK(line.cursor == 0 && line.ramp.remaining == 0 && line.ramp.wet_gain == 0.0f);
    CHECK(wsg_bypass_line_tail_margin(&line) == margin);
    for (float x : ring) CHECK(x == 0.0f);
    for (unsigned n = 0; n <= delay; ++n) {
        float io[2] = {n == 0 ? 1.0f : 0.0f, n == 0 ? -0.5f : 0.0f};
        wsg_bypass_line_step_action(&line, io, 0, 0, WSG_FAULT_ACTION_BYPASS_DRY, nullptr, io);
        CHECK(io[0] == (n == delay ? 1.0f : 0.0f));
        CHECK(io[1] == (n == delay ? -0.5f : 0.0f));
    }
    CHECK(line.prefill_frames == 2 * delay && line.cursor == delay + 1);
    CHECK(line.auto_bypass_frames == recovery - decision + 1);
    CHECK(line.wet_frames == frames - delay - (recovery - decision));
}

#endif
