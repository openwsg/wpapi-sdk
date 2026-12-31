/* Shared OpenWSG Win64 route stub: Windows hosts only LV1 control/UI; all DSP runs on Linux SGS. */
#include "native/wsg_process.h"
#include "native/wsg_buffer_checks.h"

static void wsg_win_route_stub(WsgAudioBuffer *in, int32_t ni, int32_t n,
                               WsgAudioBuffer *out, int32_t no, int32_t *done) {
    if (!done) return;
    *done = 0;
    if (ni <= 0 || no <= 0 || n <= 0 || !wsg_check_audio(in, ni, out, no, n, 1)) return;
    for (int32_t c = 0; c < no; ++c) {
        for (int32_t i = 0; i < n; ++i) wsg_store_sample(out + c, i, 0.0f);
    }
    *done = n;
}
#include "win_stub_exports.inc"
