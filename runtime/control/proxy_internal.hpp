#ifndef OPENWSG_PROXY_INTERNAL_HPP
#define OPENWSG_PROXY_INTERNAL_HPP
// Shared internal contract for Win64 SFWP_PROXY control DLL translation units.
// Keeps instance pool (proxy_registry.cpp), coefficient/notification transactions
// (proxy_transaction.cpp), DPI/event probes (proxy_dpi.cpp),
// UI rendering/cache (proxy_ui.cpp), and input/hit-testing
// (proxy_input.cpp) isolated in single-owner translation units.
#ifdef SFWP_PROXY

#include "sfwp/lab.h"
#include "sfwp/control_registry.hpp"
#include "sfwp/host_buffer.hpp"
#include "proxy_runtime.hpp"
#include "sfwp/automation.hpp"
#include "sfwp/control_info.hpp"
#include "gui/viewport_transform.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

extern "C" int sfwpReadRefs(void *, int, int64_t *, int64_t *);
extern "C" int sfwpLoadStates(void *, const void *, uint32_t, int);
extern "C" bool sfwpLiveLocked(void *) noexcept;
extern "C" bool sfwpValidEdit(unsigned,unsigned) noexcept;
extern "C" double sfwpPanelValue(void *,unsigned,double);
extern "C" uint64_t sfwpRevision(void *, int);
extern "C" void sfwpResetTransport(void *) noexcept;
extern "C" uint32_t sfwpCurrentBindingEpoch(void) noexcept;
extern "C" uint32_t sfwpCurrentClipResetGen(void) noexcept;
#ifndef SFWP_DIRECT
extern "C" int sfwpBindTemplate(void *, unsigned, unsigned, unsigned) noexcept;
#endif
#if defined(SFWP_BLOCK_EFFECT) && __has_include("project_delay.hpp")
#define SFWP_PARAMETER_DELAY
extern "C" int sfwpCommittedDelay(const SfHandle *) noexcept;
extern "C" bool sfwpCheckDelay(const SfParams *) noexcept;
#endif

extern "C" SFWP_EXPORT int WP_SetProcessActive(void *key, bool on);
extern "C" SFWP_EXPORT int WP_SetBypass(void *key, bool x);
extern "C" SFWP_EXPORT int WP_SetMute(void *key, bool x);
extern "C" SFWP_EXPORT int WP_SetActiveSetupType(void *key, uint32_t id);
extern "C" SFWP_EXPORT int WP_SetControllerValueFromText(void *key, int index, const char *text, bool *ok);
extern "C" SFWP_EXPORT int WP_ResetAudioBuffers(void *key);
extern "C" SFWP_EXPORT int WP_MetersReadFromDSP(void *key);
extern "C" SFWP_EXPORT int WP_MetersResetClip(void *key, uint32_t ch);
extern "C" SFWP_EXPORT int WP_MetersGetValue(void *key, uint32_t i, double *level, int *clip);
extern "C" SFWP_EXPORT int WP_GetPluginInfo_double(void *key, uint32_t which, double *out, int64_t i);

namespace sfwpDpi {
void initDpiState(sfbridge::Native &n) noexcept;
sfbridge::EventDetails readEventDetails(const RuntimeProbes &probes, const void *eventData) noexcept;
} // namespace sfwpDpi

namespace sfproxy {

bool isProcessTerminating() noexcept;
void noteProcessTerminating() noexcept;

class ControlMutex {
#ifdef _WIN32
    SRWLOCK srw = SRWLOCK_INIT;
    std::atomic<DWORD> owner{0};
    uint32_t recursion = 0;
public:
    constexpr ControlMutex() noexcept = default;
    ~ControlMutex() = default;
    ControlMutex(const ControlMutex &) = delete;
    ControlMutex &operator=(const ControlMutex &) = delete;
    void lock() noexcept {
        const DWORD self = GetCurrentThreadId();
        if (owner.load(std::memory_order_relaxed) == self) {
            ++recursion;
            return;
        }
        AcquireSRWLockExclusive(&srw);
        owner.store(self, std::memory_order_relaxed);
        recursion = 1u;
    }
    void unlock() noexcept {
        if (--recursion == 0u) {
            owner.store(0u, std::memory_order_relaxed);
            ReleaseSRWLockExclusive(&srw);
        }
    }
    bool try_lock() noexcept {
        const DWORD self = GetCurrentThreadId();
        if (owner.load(std::memory_order_relaxed) == self) {
            ++recursion;
            return true;
        }
        if (!TryAcquireSRWLockExclusive(&srw)) return false;
        owner.store(self, std::memory_order_relaxed);
        recursion = 1u;
        return true;
    }
#else
    CRITICAL_SECTION section;
public:
    ControlMutex() noexcept { InitializeCriticalSection(&section); }
    ~ControlMutex() { DeleteCriticalSection(&section); }
    ControlMutex(const ControlMutex &) = delete;
    ControlMutex &operator=(const ControlMutex &) = delete;
    void lock() noexcept { EnterCriticalSection(&section); }
    void unlock() noexcept { LeaveCriticalSection(&section); }
    bool try_lock() noexcept { return TryEnterCriticalSection(&section) != 0; }
#endif
};

struct Slot {
    SfLabBinding b{};
    SfHandle h{};
    uint64_t image = 0;
    int processor = -1;
    std::unique_ptr<sfbridge::Native> native;
    ControlMutex control;
    std::atomic<void *> key{nullptr};
    unsigned depth = 0;
    std::thread::id outerThread{};
    bool requested = false, prepared = false, dispatching = false, deleting = false;
    uint64_t recallEpoch = 0;
    bool releasePending = false;
    std::unique_ptr<sfwp::automation::Gesture[]> gestures;
    double applicationScale = 0, primaryScale = 0;
    bool actualScaleKnown = false;

    bool suspend() const noexcept { return !dispatching; }
    void clearLevels() noexcept {
        native->clearMeterDisplay();
    }
    const SfApi &api() const noexcept { return *b.api; }
    int32_t reportedDelay() const noexcept {
#ifdef SFWP_DIRECT
        return native->delay.reported;
#elif defined(SFWP_PARAMETER_DELAY)
        return sfwpCommittedDelay(&h);
#else
        return int32_t(api().descriptor->latency);
#endif
    }
    void syncDelayTracking() noexcept {
        if (!native) return;
        const int32_t current = reportedDelay();
        if (current != native->lastNotifiedDelay) {
            native->lastNotifiedDelay = current;
            ++native->delayChangeGeneration;
            native->invalidateViews();
        }
    }
    void controlsChanged() noexcept {
        native->markCoefsDirty();
        syncDelayTracking();
    }
    bool valid(int64_t index) const noexcept {
        return index >= 0 && index < SFWP_PARAMS && index < api().descriptor->count;
    }
    int assignFixedText(void *fixed, const char *text) const noexcept {
        // V17 WCFixedStringBase reserves the trailing NUL outside capacity.
        struct Header { char *data; uint64_t capacity; };
        if (!sfwp::host::validBytes(fixed, sizeof(Header)) || !text) return SF_INVALID;
        const auto dst = sfwp::host::load<Header>(fixed);
        const auto length = std::strlen(text);
        if (!sfwp::host::validBytes(dst.data, length + 1)) return SF_INVALID;
        if (length > dst.capacity) return SF_SIZE;
        if (!b.assignText) return SF_STATE;
        try { return b.assignText(fixed, text) == fixed ? SF_OK : SF_INTERNAL; }
        catch (...) { return SF_INTERNAL; }
    }
    // A V17 memory object owns the byte span until the next host callback.
    // Check its declared shape before borrowing any storage.
    int borrowBytes(const void *object, SfBytes &out, uint64_t minBytes, uint64_t maxBytes,
                    uint64_t stride = 1) const noexcept {
        if (!sfwp::host::validBytes(object, sizeof(void *)) || !stride) return SF_INVALID;
        if (!b.getLength || !b.getBytes) return SF_STATE;
        try {
            const auto n = b.getLength(object);
            if (n < minBytes || n > maxBytes || n % stride) return SF_SIZE;
            auto *p = n ? static_cast<const char *>(b.getBytes(object)) : nullptr;
            if (n && !sfwp::host::validBytes(p, n)) return SF_INVALID;
            out = {const_cast<char *>(p), n, n};
            return SF_OK;
        } catch (...) { return SF_INTERNAL; }
    }
    double state(int i, double value) const {
        const auto &p = api().descriptor->params[i];
        return sfwp::controls::state(p, i, value);
    }
    double physical(int i, double value) const {
        const auto &p = api().descriptor->params[i];
        return sfwp::controls::physical(p, i, value);
    }
};

static_assert(std::atomic<void *>::is_always_lock_free && std::atomic<uint64_t>::is_always_lock_free);

constexpr unsigned capacity = 1024;

Slot *find(void *key) noexcept;
Slot *findByHandle(void *instance) noexcept;
Slot *cellAt(unsigned index) noexcept;
bool slotExistsLockFree(void *key) noexcept;

// Explicit RAII control-thread guard owning the per-instance ControlMutex and
// nested call depth counter. Never leak naked Slot* pointers past this scope.
struct Control {
    Slot *slot = nullptr;
    std::unique_lock<ControlMutex> lock;
    explicit Control(void *key);
    ~Control();
    Control(const Control &) = delete;
    Control &operator=(const Control &) = delete;

    explicit operator bool() const noexcept { return slot != nullptr; }
    Slot *get() const noexcept { return slot; }
    Slot &operator*() const noexcept { return *slot; }
    Slot *operator->() const noexcept { return slot; }
    bool isTopLevel() const noexcept { return slot && slot->depth == 1 && !slot->dispatching; }
};

using LockedSlot = Control;

// Explicit, auditable scoped accessors replacing implicit macro-expanded control flow.
template <typename Fn>
inline int withControl(void *key, Fn &&fn) {
    Control guard(key);
    if (!guard) return SF_STATE;
    return fn(guard, *guard.slot);
}

template <typename Fn>
inline int withSlot(void *key, Fn &&fn) {
    Control guard(key);
    if (!guard) return SF_STATE;
    return fn(*guard.slot);
}

template <typename Fn>
inline int withReadOnlySlot(void *key, Fn &&fn) {
    Control guard(key);
    if (!guard) return SF_STATE;
    return fn(static_cast<const Slot &>(*guard.slot));
}

template <typename Fn>
inline int withSlotByHandle(void *instance, Fn &&fn) {
    Slot *item = findByHandle(instance);
    if (!item) return SF_STATE;
    Control guard(item->key.load());
    if (guard.slot != item) return SF_STATE;
    return fn(guard, *item);
}

struct RpcAccess {
    Control &access;
    unsigned char *original;
    const SfCall &local;
};

using BufferDescription = Wp17Buffer;

enum class Notice { begin, value, end };

void presetModified(Control &access, uint32_t setup);
void notify(Control &access, int index, Notice phase, double state = 0);
void endGestures(Control &access);
void recalled(Control &access, bool isSceneRecall = true);
int switchSetup(Control &access, uint32_t id);

bool stillCurrent(Slot &slot, const sfwp::controls::Change *changes, unsigned count,
                  uint64_t epoch, uint32_t setup, bool after);
enum class PanelCommit { rejected, applied, resync };
int snapshotPacket(Control &access, BufferDescription **out,
                   const sfwp::controls::Change *changes = nullptr,
                   unsigned count = 0, PanelCommit *result = nullptr);
int userEdit(Control &access, int index, double value, bool continuous = false);
int userEdits(Control &access, sfwp::controls::Change *changes, unsigned count, bool continuous);
int updateAlgorithm(Control &guard);
int commitMidiControlChange(Control &guard, const SfMidi &cc);
int resetClipChannel(Control &guard, uint32_t ch);
int resetAudioBuffersLocked(Slot &s);
void flushDirtyCoefs(Control &guard);
void releaseStaleMeterBuffer(Control &guard);

} // namespace sfproxy

#define API extern "C" SFWP_EXPORT int

#endif // SFWP_PROXY
#endif // OPENWSG_PROXY_INTERNAL_HPP
