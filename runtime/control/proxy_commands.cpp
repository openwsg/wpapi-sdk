// Pure LV1 V17 text command bridge (`WP_TextCommand` / `WP_TextCommandWithReply`).
#ifdef SFWP_PROXY
#include "proxy_internal.hpp"
#include <cstring>

using sfproxy::Control;

static int command(Control &guard, const char *str, void *reply) {
    auto &slot = *guard.slot;
    if (!str) return SF_INVALID;
    if (reply && !slot.b.assignBytes) return SF_STATE;
    size_t n = 0;
    while (n < 256 && str[n]) ++n;
    if (!n || n == 256) return SF_INVALID;
    char buf[512]{};
    SfText out{buf, sizeof(buf), 0};
    const int rc = slot.api().WP_TextCommandWithReply(&slot.h, str, &out);
    if (!rc && !std::strcmp(str, "reset")) {
        slot.native->invalidateViews();
        slot.controlsChanged();
    }
    if (rc || !reply) return rc;
    if (out.length >= sizeof(buf)) return SF_SIZE;
    try { return slot.b.assignBytes(reply, buf, out.length); }
    catch (...) { return SF_INTERNAL; }
}

API WP_TextCommand(void *key, const char *str) {
    return sfproxy::withControl(key, [str](Control &guard, sfproxy::Slot &) -> int {
        return command(guard, str, nullptr);
    });
}

API WP_TextCommandWithReply(void *key, const char *str, void *reply) {
    if (!reply) return SF_INVALID;
    return sfproxy::withControl(key, [str, reply](Control &guard, sfproxy::Slot &) -> int {
        return command(guard, str, reply);
    });
}

#endif // SFWP_PROXY
