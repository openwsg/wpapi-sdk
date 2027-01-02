// Host-side fixture generator only. The plugin, not the verifier, owns Coefs.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "native/wsg_process.h"
#include "native/wsg_latency.h"
#include "parameter_ids.h"
#include "layout.h"

int main(int argc, char **argv) {
#ifdef WSG_ENC_EMPTY
    (void)argc; (void)argv;
    return 0;
#else
    if (argc < 5 || argc > 1028) return 2;
    const uint32_t rate = std::strtoul(argv[1], nullptr, 10), n = argc - 4;
    const int muted = std::atoi(argv[2]), bypassed = std::atoi(argv[3]);
    double vals[1024]{};
    for (uint32_t i = 0; i < n; ++i) vals[i] = std::strtod(argv[4 + i], nullptr);
#if defined(WSG_ENC_COMP) && defined(PROJECT_COEFFICIENTS)
    using TargetCoef = PROJECT_COEFFICIENTS(WSG_ENC_COMP, WSG_ENC_KIND);
#else
    using TargetCoef = ProjectCoefficients;
#endif
    TargetCoef c;
    std::memset(&c, 0, sizeof(c));
#ifdef PROJECT_SET_TEST_RATE
    const uint32_t fs = rate ? rate : WSG_FIXTURE_RATE;
#else
    const uint32_t fs = rate;
#endif
#if defined(WSG_ENC_COMP) && defined(PROJECT_ENCODER)
    #define WSG_DO_ENCODE PROJECT_ENCODER(WSG_ENC_COMP, WSG_ENC_KIND)
#elif defined(PROJECT_LATENCY_RULE)
    #define WSG_DO_ENCODE project_encode_at
#else
    #define WSG_DO_ENCODE project_encode
#endif
#ifdef PROJECT_LATENCY_RULE
    WsgDelayPlan dp{};
    wsg_make_delay_plan(0.0, &dp);
    if (!WSG_DO_ENCODE(&c, fs, vals, n, muted, bypassed, &dp)) return 3;
#else
    if (!WSG_DO_ENCODE(&c, fs, vals, n, muted, bypassed)) return 3;
#endif
#ifdef PROJECT_STAMP_HISTORY
    PROJECT_STAMP_HISTORY(&c, 1u);
#endif
#ifdef PROJECT_SET_TEST_RATE
    if (!rate) PROJECT_SET_TEST_RATE(&c, 0u);
#endif
    return std::fwrite(&c, 1, sizeof(c), stdout) == sizeof(c) ? 0 : 4;
#endif
}
