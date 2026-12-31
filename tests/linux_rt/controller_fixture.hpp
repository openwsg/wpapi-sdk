#ifndef OPENWSG_CONTROLLER_FIXTURE_HPP
#define OPENWSG_CONTROLLER_FIXTURE_HPP

#include <initializer_list>

namespace controller_fixture {

// Independent oracle: rescan the entire prefix, not a queue of recent faults.
// The three policies see exactly the same edges, including during recovery.
inline void all_sequences(WsgFaultPolicy policy, WsgFaultAction fallback) {
    constexpr uint64_t at[] = {
        0, 17, 256, 257, 1536, 16001, 31671, 47999, 48017, 48018, 63000, 112000
    };
    for (unsigned mask = 0; mask < (1u << 12); ++mask) {
        WsgFaultController ctrl{};
        CHECK(wsg_fault_controller_init(&ctrl, policy, 48000));
        const auto valid = [mask](unsigned i) { return (mask & (1u << i)) != 0; };
        bool armed = false, locked = false;
        for (unsigned i = 0; i < 12; ++i) {
            unsigned edges = 0;
            for (unsigned j = 1; j <= i; ++j) {
                if (valid(j - 1) && !valid(j) && at[i] - at[j] < 48000) ++edges;
            }
            locked |= edges >= 3;
            armed |= valid(i);
            const bool ready = valid(i) && !locked &&
                (policy != WSG_FAULT_BYPASS_DRY || (i && valid(i - 1)));
            const auto expected = ready ? WSG_FAULT_ACTION_WET :
                (!armed && policy == WSG_FAULT_HOLD_SAFE_COEFFS) ?
                WSG_FAULT_ACTION_BYPASS_DRY : fallback;
            CHECK(wsg_fault_controller_hop(&ctrl, 4, 9, at[i], valid(i)) == expected);
            CHECK(ctrl.fault_count == (edges < 3 ? edges : 3));
            CHECK(ctrl.flap_locked == locked && ctrl.armed == armed);
        }
    }
}

inline void boundaries(uint32_t rate) {
    // First edge before sample-clock wrap, second after it. Place the third
    // one sample inside, exactly at, and one sample outside the window.
    for (uint32_t span = rate - 1; span <= rate + 1; ++span) {
        WsgFaultController c{};
        CHECK(wsg_fault_controller_init(&c, WSG_FAULT_BYPASS_DRY, rate));
        const uint64_t first = UINT64_MAX - 128;
        const auto hop = [&](uint64_t n, int ok) {
            return wsg_fault_controller_hop(&c, 5, 11, n, ok);
        };
        hop(first - 1, 1);
        hop(first, 0);
        hop(first + 64, 0);
        CHECK(c.fault_count == 1);
        hop(first + 129, 1);
        hop(first + 130, 0);
        hop(first + span - 1, 1);
        CHECK(hop(first + span, 0) == WSG_FAULT_ACTION_BYPASS_DRY);
        CHECK(c.fault_count == (span < rate ? 3u : 2u));
        CHECK(c.flap_locked == (span < rate));
        hop(first + span + rate, 0);
        CHECK(c.fault_count == 0 && c.flap_locked == (span < rate));
    }
}

inline void recovery(WsgFaultPolicy policy, WsgFaultAction fallback) {
    WsgFaultController c{};
    CHECK(wsg_fault_controller_init(&c, policy, 48000));
    uint64_t n = 0;
    const auto hop = [&](uint32_t session, int ok) {
        n += 64;
        return wsg_fault_controller_hop(&c, 7, session, n, ok);
    };
    const auto cold = policy == WSG_FAULT_MUTE_SMOOTH
        ? WSG_FAULT_ACTION_MUTE : WSG_FAULT_ACTION_BYPASS_DRY;
    CHECK(hop(0, 1) == cold && !c.armed);
    CHECK(hop(40, 0) == cold && !c.fault_count);
    for (unsigned i = 0; i < 2; ++i) {
        hop(40, 1);
        CHECK(hop(40, 0) == fallback);
    }
    CHECK(c.fault_count == 2 && !c.flap_locked);
    hop(41, 1);
    CHECK(c.fault_count == 0 && c.armed);
    for (unsigned i = 1; i <= 3; ++i) {
        CHECK(hop(41, 1) == WSG_FAULT_ACTION_WET);
        CHECK(hop(0, 0) == fallback);  // loss of service, not a new session
        CHECK(hop(0, 0) == fallback && c.fault_count == i);
        CHECK(c.session_id == 41 && c.flap_locked == (i == 3));
        if (i < 3) hop(41, 1);
    }
    const auto locked = c;
    n += 48000;
    for (uint32_t session : {41u, 41u, 0u, 0u, 40u, 40u}) {
        CHECK(hop(session, 1) == fallback);
        CHECK(c.flap_locked && c.armed && c.session_id == 41);
        // Two fresh but still locked hops followed by one new disconnect.
        CHECK(c.fault_count == (session == 41 ? 0u : 1u));
    }
    CHECK(hop(42, 1) == fallback && c.flap_locked);
    CHECK(hop(42, 0) == fallback && c.valid_hops == 0);
    CHECK(hop(42, 1) == fallback && c.flap_locked);
    CHECK(hop(42, 1) == WSG_FAULT_ACTION_WET && !c.flap_locked);

    c = locked;
    CHECK(hop(42, 1) == fallback && c.flap_locked);
    CHECK(hop(43, 1) == fallback && c.flap_locked); // cannot combine sessions
    CHECK(hop(43, 1) == WSG_FAULT_ACTION_WET && !c.flap_locked);

    c = locked;
    CHECK(wsg_fault_controller_hop(&c, 8, 41, 0, 0) == cold);
    CHECK(!c.flap_locked && !c.fault_count && !c.armed && !c.valid_hops);
    CHECK(c.binding_epoch == 8 && c.policy == policy && c.sample_rate == 48000);
}

} // namespace controller_fixture

inline void test_controller_fixture() {
    using namespace controller_fixture;
    WsgFaultController c{};
    CHECK(!wsg_fault_controller_init(nullptr, WSG_FAULT_BYPASS_DRY, 48000));
    CHECK(!wsg_fault_controller_init(&c, WSG_FAULT_BYPASS_DRY, 0));
    CHECK(wsg_fault_controller_hop(&c, 1, 1, 0, 1) == WSG_FAULT_ACTION_BYPASS_DRY);
    boundaries(48000);
    boundaries(96000);
    for (const auto p : {WSG_FAULT_BYPASS_DRY, WSG_FAULT_HOLD_SAFE_COEFFS, WSG_FAULT_MUTE_SMOOTH}) {
        const auto fallback = p == WSG_FAULT_HOLD_SAFE_COEFFS ? WSG_FAULT_ACTION_HOLD_WET :
                              p == WSG_FAULT_MUTE_SMOOTH ? WSG_FAULT_ACTION_MUTE :
                              WSG_FAULT_ACTION_BYPASS_DRY;
        all_sequences(p, fallback);
        recovery(p, fallback);
    }
    // Nonzero session rollover: zero does not qualify, one is the successor.
    CHECK(wsg_fault_controller_init(&c, WSG_FAULT_BYPASS_DRY, 48000));
    for (unsigned i = 0; i < 6; ++i)
        wsg_fault_controller_hop(&c, 2, UINT32_MAX, i, i % 2 == 0);
    CHECK(c.flap_locked);
    CHECK(wsg_fault_controller_hop(&c, 2, 0, 6, 1) == WSG_FAULT_ACTION_BYPASS_DRY);
    CHECK(wsg_fault_controller_hop(&c, 2, 1, 7, 1) == WSG_FAULT_ACTION_BYPASS_DRY);
    CHECK(wsg_fault_controller_hop(&c, 2, 1, 8, 1) == WSG_FAULT_ACTION_WET);
    CHECK(!c.flap_locked && c.session_id == 1);
}

#endif
