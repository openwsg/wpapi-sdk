// Host-side fixture generator only. The plugin, not the verifier, owns Coefs.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "native/wsg_process.h"
#include "native/wsg_latency.h"
#include "parameter_ids.h"
#include "layout.h"

int main(int argc, char **argv) {
    if (argc < 5 || argc > 1028) return 2;
    const uint32_t rate = std::strtoul(argv[1], nullptr, 10), n = argc - 4;
    const int muted = std::atoi(argv[2]), bypassed = std::atoi(argv[3]);
    double vals[1024]{};
    for (uint32_t i = 0; i < n; ++i) vals[i] = std::strtod(argv[4 + i], nullptr);
    ProjectCoefficients c;
    std::memset(&c, 0, sizeof(c));
    // Layouts whose encoder rejects 0 Hz can supply a test-only rate mutator.
#ifdef PROJECT_SET_TEST_RATE
    const uint32_t fs = rate ? rate : WSG_FIXTURE_RATE;
#else
    const uint32_t fs = rate;
#endif
#ifdef PROJECT_LATENCY_RULE
    WsgDelayPlan dp{};
    wsg_make_delay_plan(0.0, &dp);
    if (!project_encode_at(&c, fs, vals, n, muted, bypassed, &dp)) return 3;
#else
    if (!project_encode(&c, fs, vals, n, muted, bypassed)) return 3;
#endif
#ifdef PROJECT_STAMP_HISTORY
    PROJECT_STAMP_HISTORY(&c, 1u);
#endif
#ifdef PROJECT_SET_TEST_RATE
    if (!rate) PROJECT_SET_TEST_RATE(&c, 0u);
#endif
    return std::fwrite(&c, 1, sizeof(c), stdout) == sizeof(c) ? 0 : 4;
}
