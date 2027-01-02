#ifdef SFWP_PROXY
#include "proxy_internal.hpp"

namespace sfproxy {

namespace {
[[gnu::used, gnu::section(".wsgbind"), gnu::aligned(1)]]
static const char wavesBinding[] = "OPENWSG_WAVESLIB_BIND=" SF_PROFILE_VERSION "|" SF_PROFILE_DLL "|" SF_TAG "|" SF_GS_TAG;

// Single-TU owner of the stable 1024-cell instance pool and creation mutex.
Slot cells[capacity];
ControlMutex registry;
std::atomic<bool> processTerminating{false};
} // namespace

bool isProcessTerminating() noexcept {
    return processTerminating.load(std::memory_order_acquire);
}

void noteProcessTerminating() noexcept {
    processTerminating.store(true, std::memory_order_release);
}

Slot *find(void *key) noexcept {
    if (!key) return nullptr;
    auto start = (reinterpret_cast<uintptr_t>(key) >> 4) % capacity;
    for (unsigned i = 0; i < capacity; ++i) {
        auto &s = cells[(start + i) % capacity];
        if (s.key.load() == key) return &s;
    }
    return nullptr;
}

Slot *findByHandle(void *instance) noexcept {
    if (!instance) return nullptr;
    for (unsigned i = 0; i < capacity; ++i) {
        if (&cells[i].h == instance) return &cells[i];
    }
    return nullptr;
}

Slot *cellAt(unsigned index) noexcept {
    return index < capacity ? &cells[index] : nullptr;
}

bool slotExistsLockFree(void *key) noexcept {
    return find(key) != nullptr;
}

Control::Control(void *key) {
    auto *s = find(key);
    if (!s) return;
    lock = std::unique_lock<ControlMutex>(s->control);
    if (s->key.load() == key && s->h.object && !s->deleting) {
        slot = s;
        if (++s->depth == 1) s->outerThread = std::this_thread::get_id();
    }
}

Control::~Control() {
    if (!slot) return;
    if (slot->depth == 1 && slot->releasePending && slot->native) {
        slot->releasePending = false;
        endGestures(*this);
        slot->releasePending = false;
    }
    --slot->depth;
}

} // namespace sfproxy

API WP_CreateInstance(void *key) {
    if (!key) return SF_STATE;
    try {
        auto native = std::make_unique<sfbridge::Native>();
        SfLabBinding binding{};
        if (!native->open(key, binding)) return SF_FORMAT;
        auto gestures = std::make_unique<sfwp::automation::Gesture[]>(binding.api->descriptor->count);
        std::lock_guard<sfproxy::ControlMutex> create(sfproxy::registry);
        if (sfproxy::find(key)) return SF_STATE;
        auto start = (reinterpret_cast<uintptr_t>(key) >> 4) % sfproxy::capacity;
        for (unsigned i = 0; i < sfproxy::capacity; ++i) {
            auto &slot = sfproxy::cells[(start + i) % sfproxy::capacity];
            if (slot.key.load()) continue;
            std::unique_lock<sfproxy::ControlMutex> lock(slot.control, std::try_to_lock);
            if (!lock || slot.depth || slot.key.load()) continue;
            int rc = binding.api->WP_CreateInstance(&slot.h);
            if (rc) return rc;
            SfRequirements req{};
#ifdef SFWP_DIRECT
            const auto &config = native->delayConfig;
            rc = sfwpBindLayout(&slot.h, config.component, config.route, config.rate);
#else
            rc = sfwpBindTemplate(&slot.h, sfbridge::code(binding.symbol), binding.outputs, binding.rateLimit);
#endif
            if (!rc) rc = binding.api->WP_LocateDSP(&slot.h, &req);
            if (!rc && (req.stateBytes != uint64_t(native->stateWords) * 4 ||
                        req.coefBytes != uint64_t(native->coefficientWords) * 4)) {
                rc = SF_FORMAT;
            }
            if (!rc) rc = binding.api->WP_InitInstanceData(&slot.h);
            if (rc) {
                binding.api->WP_DeleteInstance(&slot.h);
                return rc;
            }
            slot.b = binding;
            slot.native = std::move(native);
            slot.gestures = std::move(gestures);
            slot.requested = slot.prepared = false;
            slot.deleting = false;
            slot.image = 0;
            slot.processor = -1;
            slot.releasePending = false;
            slot.recallEpoch = 0;
            slot.applicationScale = slot.primaryScale = 0;
            slot.actualScaleKnown = false;
            slot.native->lastNotifiedDelay = slot.reportedDelay();
            slot.native->delayChangeGeneration = 0;
            sfwpDpi::initDpiState(*slot.native);
            slot.clearLevels();
            slot.key.store(key);
            return SF_OK;
        }
        return SF_STATE;
    } catch (...) {
        return SF_INTERNAL;
    }
}

API WP_DeleteInstance(void *key) {
    return sfproxy::withControl(key, [](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (s.depth != 1 || !s.suspend() || s.deleting) return SF_STATE;
        s.deleting = true;
        struct DeleteGuard {
            sfproxy::Slot &slot;
            bool committed = false;
            ~DeleteGuard() { if (!committed) slot.deleting = false; }
        } deletingScope{s};
        sfproxy::endGestures(guard);
        int stop = s.api().WP_SetProcessActive(&s.h, false);
        if (stop) return stop;
        int rc = s.api().WP_DeleteInstance(&s.h);
        if (!rc) {
            deletingScope.committed = true;
            // The internal handle is now closed. Release via the original
            // executor outside the slot lock before making the cell reusable.
            sfproxy::releaseStaleMeterBuffer(guard);
            s.native->resetPrimaryInput();
            s.key.store(nullptr);
            s.native.reset();
            s.gestures.reset();
            s.b = {};
            s.releasePending = false;
            s.deleting = false;
        }
        return rc;
    });
}

#endif // SFWP_PROXY
