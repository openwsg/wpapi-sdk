#ifdef SFWP_PROXY
#include "proxy_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
struct BindingContext {
    uint32_t epoch = 0u;
    uint32_t clipResetGen = 0u;
};
thread_local BindingContext bindingContext{};

struct ScopedBindingEpoch {
    BindingContext prev;
    explicit ScopedBindingEpoch(uint32_t nextEpoch, uint32_t nextClipResetGen = 0u) noexcept
        : prev(bindingContext) {
        bindingContext = {nextEpoch, nextClipResetGen};
    }
    ~ScopedBindingEpoch() noexcept {
        bindingContext = prev;
    }
    ScopedBindingEpoch(const ScopedBindingEpoch &) = delete;
    ScopedBindingEpoch &operator=(const ScopedBindingEpoch &) = delete;
};
} // namespace

extern "C" uint32_t sfwpCurrentBindingEpoch(void) noexcept {
    const uint32_t ep = bindingContext.epoch;
    return ep != 0u ? ep : 1u;
}

extern "C" uint32_t sfwpCurrentClipResetGen(void) noexcept {
    return bindingContext.clipResetGen & 0x00FFFFFFu;
}

namespace sfproxy {

void presetModified(Control &access, uint32_t setup) {
    auto &s = *access.slot;
    auto &n = *s.native;
    if (!access.isTopLevel() || !n.allocate || !n.primaryView ||
        (setup != SFWP_SETUP_A && setup != SFWP_SETUP_B)) {
        return;
    }
    const auto exec = n.allocate;
    const auto reference = n.reference;
    const uintptr_t bank = setup == SFWP_SETUP_B ? 1 : 0;
    s.dispatching = true;
    access.lock.unlock();
    try {
        (void)exec(36, reference, reinterpret_cast<void *>(bank),
                   reinterpret_cast<void *>(uintptr_t(1)), nullptr);
    } catch (...) {}
    access.lock.lock();
    s.dispatching = false;
}

void notify(Control &access, int index, Notice phase, double state) {
    auto &s = *access.slot;
    if (!access.isTopLevel() || !s.valid(index)) return;
    auto &gesture = s.gestures[index];
    if (gesture.active() == (phase == Notice::begin)) return;
    auto &n = *s.native;
    sfwp::automation::Binding b{n.allocate, n.reference};
    if (!n.primaryView || !b.callback || sfwpReadRefs(&s.h, index, &b.ref1, &b.ref2) || !b.ref1) {
        gesture.reset();
        return;
    }
    s.dispatching = true;
    access.lock.unlock();
    if (phase == Notice::begin) gesture.begin(b);
    else if (phase == Notice::value) gesture.value(b, state);
    else if (!gesture.end(b)) gesture.reset();
    access.lock.lock();
    s.dispatching = false;
}

void endGestures(Control &access) {
    auto &s = *access.slot;
    for (unsigned i = 0; i < s.api().descriptor->count; ++i) {
        if (s.gestures[i].active()) notify(access, int(i), Notice::end);
    }
}

void recalled(Control &access, bool isSceneRecall) {
    auto &s = *access.slot;
    ++s.recallEpoch;
    s.native->releaseCapture();
    for (auto &contact : s.native->fingers[1]) contact = {};
    const bool bumpEpoch = s.native->bindingGeneration > 0u &&
                           (isSceneRecall || s.native->located || s.native->remoteMetersActive());
    s.native->invalidateTelemetryLifecycle(bumpEpoch);
    s.native->invalidateViews();
    s.releasePending = true;
    if (isSceneRecall && s.native->bindingGeneration > 0u && s.prepared &&
        s.native->allocate && !s.native->paused && access.isTopLevel()) {
        s.syncDelayTracking();
        (void)snapshotPacket(access, nullptr);
    }
}

int switchSetup(Control &access, uint32_t id) {
    auto &s = *access.slot;
    uint32_t old = 0;
    int rc = s.api().WP_GetActiveSetupType(&s.h, &old);
    if (!rc) rc = s.api().WP_SetActiveSetupType(&s.h, id);
    if (!rc && old != id) {
        recalled(access);
        s.syncDelayTracking();
    }
    return rc;
}

bool stillCurrent(Slot &slot, const sfwp::controls::Change *changes, unsigned count,
                  uint64_t epoch, uint32_t setup, bool after) {
    uint32_t bank = 0;
    if (epoch != slot.recallEpoch || slot.api().WP_GetActiveSetupType(&slot.h, &bank) || setup != bank) {
        return false;
    }
    for (unsigned j = 0; j < count; j++) {
        const auto &c = changes[j];
        if (!after && sfwpRevision(&slot.h, c.index) != c.revision) return false;
        double actual = 0;
        if (slot.api().WP_GetParamState(&slot.h, c.index, &actual) ||
            actual != (after ? c.value : c.before)) {
            return false;
        }
    }
    return true;
}

int snapshotPacket(Control &access, BufferDescription **out,
                   const sfwp::controls::Change *changes,
                   unsigned count, PanelCommit *result) {
    auto &slot = *access.slot;
    auto &n = *slot.native;
    if (!n.allocate || !access.isTopLevel()) return SF_STATE;
    uint32_t setup = 0;
    auto *const target = n.primaryView;
    const auto epoch = slot.recallEpoch;
    const auto generation = n.bindingGeneration;
    const auto beforeAllocate = n.desiredCoefRev;
    // WP_UpdatePar returns one packet to the host; only submitted UI edits use panel locks.
    if ((out && (!sfwp::host::valid(out) || count > 1)) ||
        count > slot.api().descriptor->count || (count && !sfwp::host::valid(changes, count))) return SF_INVALID;
    for (unsigned j = 0; j < count; ++j) {
        const auto &c = changes[j];
        if (!slot.valid(c.index) ||
            !sfwp::controls::validPhysical(slot.api().descriptor->params[c.index], c.index, c.value)) return SF_INVALID;
    }
    if (!out && count && !target) return SF_STATE;
    if (count && slot.api().WP_GetActiveSetupType(&slot.h, &setup)) return SF_STATE;
    auto panelAllowed = [&] {
        for (unsigned i = 0; i < count; ++i) {
            const auto &c = changes[i];
            if (!sfwpValidEdit(c.index, count) || sfwpPanelValue(&slot.h, c.index, c.value) != c.value) {
                return false;
            }
        }
        return true;
    };
    if (!out && !panelAllowed()) return SF_STATE;
    auto current = [&](bool after) {
        return n.primaryView == target && stillCurrent(slot, changes, count, epoch, setup, after);
    };
    slot.dispatching = true;
    struct Dispatch { Slot &s; ~Dispatch() { s.dispatching = false; } } finish{slot};
    auto callback = [&](int op, BufferDescription *request, BufferDescription **reply) {
        const auto allocate = n.allocate;
        const auto reference = n.reference;
        access.lock.unlock();
        int rc = SF_INTERNAL;
        try { rc = allocate(op, reference, request, nullptr, reply); }
        catch (...) { rc = SF_INTERNAL; }
        access.lock.lock();
        return rc;
    };
    const int32_t targetOffset = n.offset;
    BufferDescription ask{};
    ask.memType = WP17_MEM_COEFS;
    ask.access = WP17_RW_WRITE;
    ask.extIndex = 1;
    ask.offset = targetOffset;
    ask.words = n.coefficientWords;
    ask.reference = n.reference;
    BufferDescription *packet = nullptr;
    auto commitOffline = [&]() -> int {
        if (generation != n.bindingGeneration || beforeAllocate != n.desiredCoefRev || !current(false)) {
            return SF_STATE;
        }
        if (!panelAllowed()) {
            if (result) *result = PanelCommit::resync;
            return SF_STATE;
        }
#ifdef SFWP_DIRECT
        WsgDelayPlan nextDelay{};
        if (!n.planDelay(n.delayConfig.rate, nextDelay)) return SF_FORMAT;
#endif
        const int localRc = sfwpCommitControls(&slot.h, changes, count);
        if (!localRc) {
#ifdef SFWP_DIRECT
            n.delay = nextDelay;
#endif
            slot.controlsChanged();
            if (result) *result = PanelCommit::applied;
        }
        return localRc;
    };
    int status = callback(WP17_ALLOCATE, &ask, &packet);
    if (status || !packet) {
        if (!out && count) return commitOffline();
        return status ? status : SF_SIZE;
    }
    const auto bytes = size_t(n.coefficientWords) * 4;
    if (!sfwp::host::valid(packet) || n.coefficientWords < 0 ||
        (bytes && !sfwp::host::validBytes(packet->data, bytes)) ||
        packet->offset != targetOffset || n.offset != targetOffset || packet->words != n.coefficientWords) {
        callback(WP17_RELEASE, packet, nullptr);
        return SF_SIZE;
    }
    if (generation != n.bindingGeneration ||
        (count && (beforeAllocate != n.desiredCoefRev || !current(false)))) {
        callback(WP17_RELEASE, packet, nullptr);
        return SF_STATE;
    }
    (void)n.syncTelemetryRateEpoch();
#ifdef SFWP_DIRECT
    {
        ScopedBindingEpoch epochScope(n.encodeBindingEpoch(), n.packedClipResetGen());
        status = sfwpEncodeControl(&slot.h, changes, count, packet->data, bytes, &n.delay);
    }
#else
    SfParams params{};
    status = bytes == sizeof(params) ? slot.api().WP_UpdateAlgBuf(&slot.h, &params) : SF_SIZE;
    if (!status) {
        for (unsigned j = 0; j < count; j++) params.values[changes[j].index] = float(changes[j].value);
#ifdef SFWP_PARAMETER_DELAY
        if (!sfwpCheckDelay(&params)) status = SF_FORMAT;
#endif
        if (!status) std::memcpy(packet->data, &params, sizeof(params));
    }
#endif
    if (!status && out && count) {
        status = slot.api().WP_SetControllerValue(&slot.h, changes->index, changes->value);
        if (!status) slot.syncDelayTracking();
    }
    if (status) {
        callback(WP17_RELEASE, packet, nullptr);
        return status;
    }
    // Reserve this candidate's revision before either unlocked callback.
    // A failed or superseded candidate leaves the actual bank due for retry.
    if (count) n.markCoefsDirty();
    const uint64_t packetRev = n.desiredCoefRev;
    if (out) {
        n.deliveredCoefs(packetRev, targetOffset, generation);
        *out = packet;
        return SF_OK;
    }
    status = callback(WP17_SUBMIT, packet, nullptr);
    const bool delivered = (status == SF_OK);
    if (count) {
        // Live Lock has its own revision: an unchanged target can now be locked.
        // Reject the whole batch and leave its revision dirty for a fresh snapshot.
        // When the DSP server is offline/unreachable (WP17_SUBMIT failed), keep
        // factory Waves behavior: commit locally and leave coefsDirty for reconnect.
        const bool unchanged = current(false);
        if (!panelAllowed()) {
            status = SF_STATE;
            if (result) *result = PanelCommit::resync;
        } else if (unchanged) {
#ifdef SFWP_DIRECT
            WsgDelayPlan nextDelay{};
            const bool delayOk = delivered || n.planDelay(n.delayConfig.rate, nextDelay);
            status = delayOk ? sfwpCommitControls(&slot.h, changes, count) : SF_FORMAT;
#else
            status = sfwpCommitControls(&slot.h, changes, count);
#endif
            if (!status) {
                if (delivered) {
                    slot.syncDelayTracking();
                } else {
#ifdef SFWP_DIRECT
                    n.delay = nextDelay;
#endif
                    slot.controlsChanged();
                }
            }
        } else if (!current(true)) {
            status = SF_STATE;
        } else if (!delivered) {
            status = SF_OK;
        }
        if (!status && result) *result = PanelCommit::applied;
    }
    const int released = callback(WP17_RELEASE, packet, nullptr);
    if (delivered && !status && generation == n.bindingGeneration) {
        n.deliveredCoefs(packetRev, targetOffset, generation);
    }
    return status ? status : released;
}

int userEdit(Control &access, int index, double value, bool continuous) {
    sfwp::controls::Change change{index, value};
    return userEdits(access, &change, 1, continuous);
}

int userEdits(Control &access, sfwp::controls::Change *changes, unsigned count, bool continuous) {
    auto &slot = *access.slot;
    if (!count || count > slot.api().descriptor->count || !sfwp::host::valid(changes, count)) return SF_INVALID;
    if (!access.isTopLevel()) return SF_STATE;
    bool changed = false;
    for (unsigned j = 0; j < count; j++) {
        auto &c = changes[j];
        if (!slot.valid(c.index)) return SF_INVALID;
        for (unsigned k = 0; k < j; k++) {
            if (changes[k].index == c.index) return SF_INVALID;
        }
        const auto &p = slot.api().descriptor->params[c.index];
        if (!sfwp::controls::validPhysical(p, c.index, c.value)) return SF_INVALID;
        c.value = sfwpPanelValue(&slot.h, c.index, sfwp::controls::snap(p, c.index, c.value));
        int rc = slot.api().WP_GetParamState(&slot.h, c.index, &c.before);
        if (rc) return rc;
        c.revision = sfwpRevision(&slot.h, c.index);
        c.active = slot.gestures[c.index].active();
        changed = changed || c.value != c.before;
    }
    if (!changed) return SF_OK;
    auto &n = *slot.native;
    const auto epoch = slot.recallEpoch;
    auto commitLocalOffline = [&]() -> int {
#ifdef SFWP_DIRECT
        WsgDelayPlan nextDelay{};
        if (!n.planDelay(n.delayConfig.rate, nextDelay)) return SF_FORMAT;
#endif
        const int localRc = sfwpCommitControls(&slot.h, changes, count);
        if (!localRc) {
#ifdef SFWP_DIRECT
            n.delay = nextDelay;
#endif
            slot.controlsChanged();
        }
        return localRc;
    };
    if (!n.primaryView) {
        return commitLocalOffline();
    }
    uint32_t setup = 0;
    if (slot.api().WP_GetActiveSetupType(&slot.h, &setup)) return SF_STATE;
    auto current = [&](bool after) {
        return stillCurrent(slot, changes, count, epoch, setup, after);
    };
    int rc = SF_OK;
    for (unsigned j = 0; j < count && current(false); j++) {
        auto &c = changes[j];
        if (c.value != c.before) notify(access, c.index, Notice::begin);
    }
    PanelCommit result = PanelCommit::rejected;
    if (!current(false)) {
        rc = SF_STATE;
    } else if (n.allocate && !n.paused && slot.requested && slot.prepared) {
        rc = snapshotPacket(access, nullptr, changes, count, &result);
        // The original packet is released and the dispatch guard has unwound.
        if (result == PanelCommit::resync && n.coefsDirty && n.allocate &&
            !n.paused && access.isTopLevel() && slot.requested && slot.prepared) {
            (void)snapshotPacket(access, nullptr);
        }
    } else {
        rc = commitLocalOffline();
        if (!rc) result = PanelCommit::applied;
    }
    if (result == PanelCommit::applied && current(true)) {
        presetModified(access, setup);
        for (unsigned j = 0; j < count && current(true); j++) {
            auto &c = changes[j];
            if (c.value != c.before) notify(access, c.index, Notice::value, slot.state(c.index, c.value));
        }
    }
    for (unsigned j = 0; j < count; j++) {
        auto &c = changes[j];
        if ((!continuous && !c.active) || rc) notify(access, c.index, Notice::end);
    }
    return rc;
}

int updateAlgorithm(Control &guard) {
    auto *s = guard.slot;
    if (!guard.isTopLevel()) return SF_STATE;
    const int rc = s->api().WP_UpdateAlg(&s->h);
    if (rc || !s->native->allocate) return rc;
    return snapshotPacket(guard, nullptr);
}

int commitMidiControlChange(Control &guard, const SfMidi &cc) {
    auto *s = guard.slot;
    const unsigned count = s->api().descriptor->count;
    uint64_t preRev[SFWP_PARAMS]{};
    double preVal[SFWP_PARAMS]{};
    for (unsigned i = 0; i < count && i < SFWP_PARAMS; ++i) {
        preRev[i] = sfwpRevision(&s->h, int(i));
        (void)s->api().WP_GetParamState(&s->h, int(i), &preVal[i]);
    }
    int rc = s->api().WP_ProcessMidi(&s->h, &cc);
    if (rc) return rc;
    int changedIndex = -1;
    double postVal = 0.0;
    bool valueChanged = false;
    for (unsigned i = 0; i < count && i < SFWP_PARAMS; ++i) {
        if (sfwpRevision(&s->h, int(i)) != preRev[i]) {
            changedIndex = int(i);
            (void)s->api().WP_GetParamState(&s->h, changedIndex, &postVal);
            valueChanged = (postVal != preVal[i]);
            break;
        }
    }
    if (changedIndex >= 0) {
        s->native->invalidateViews();
        s->controlsChanged();
        if (s->native->allocate && !s->native->paused && guard.isTopLevel()) {
            const int pushRc = updateAlgorithm(guard);
            if (pushRc) rc = pushRc;
        }
        if (!rc && valueChanged && guard.isTopLevel()) {
            uint32_t setup = 0;
            if (!s->api().WP_GetActiveSetupType(&s->h, &setup)) presetModified(guard, setup);
            const bool wasActive = s->gestures[changedIndex].active();
            if (!wasActive) notify(guard, changedIndex, Notice::begin);
            notify(guard, changedIndex, Notice::value, s->state(changedIndex, postVal));
            if (!wasActive) notify(guard, changedIndex, Notice::end);
        }
    }
    return rc;
}

void flushDirtyCoefs(Control &guard) {
    if (!guard.slot || !guard.slot->native) return;
    auto &s = *guard.slot;
    auto &n = *s.native;
    if (n.coefsDirty && n.allocate && !n.paused && guard.isTopLevel() && s.requested && s.prepared) {
        if (n.inCoefBackoff()) return;
        const int rc = snapshotPacket(guard, nullptr);
        if (rc && n.coefsDirty) n.armCoefBackoff();
    }
}

int resetClipChannel(Control &guard, uint32_t ch) {
    auto &s = *guard.slot;
    if (ch >= s.b.outputs) return SF_INVALID;
    auto &n = *s.native;
    n.remoteTelemetry.clearClip(ch);
    if (ch < WSG_TELEMETRY_MAX_CHANNELS) {
        n.spectrumLatchedClipMask &= ~(uint32_t(1u) << ch);
        if (n.spectrumActive) n.spectrumHeader.clip_mask &= ~(uint32_t(1u) << ch);
    }
    if (ch < sfbridge::outputCapacity) n.meters.clip[ch] = 0;
    n.bumpClipResetGen(ch);
    n.markCoefsDirty();
    if (n.allocate && !n.paused && guard.isTopLevel()) {
        (void)snapshotPacket(guard, nullptr);
    }
    return SF_OK;
}

} // namespace sfproxy

extern "C" int sfwpProxyUpdate(void *scope, const SfCall *call) {
    const auto *rpc = static_cast<sfproxy::RpcAccess *>(scope);
    if (!rpc || &rpc->local != call || !rpc->access.slot ||
        &rpc->access.slot->h != call->instance) {
        return SF_STATE;
    }
    return sfproxy::updateAlgorithm(rpc->access);
}

API WP_LocateDSP(void *key, const void *location, int *, int *) {
    return sfproxy::withSlot(key, [key, location](sfproxy::Slot &s) -> int {
        // The V17 instance proxy passes a char buffer. Only these two words are ours.
        if (!sfwp::host::validBytes(location, sizeof(Wp17Location)) || !s.native->allocate) return SF_INVALID;
        const auto *p = static_cast<const unsigned char *>(location);
        const auto coef = sfwp::host::load<int32_t>(p + offsetof(Wp17Location, coefficientOffset));
        const auto state = sfwp::host::load<int32_t>(p + offsetof(Wp17Location, stateOffset));
        if (coef < 0 || coef > INT32_MAX - s.native->coefficientWords ||
            state < 0 || state > INT32_MAX - s.native->stateWords) {
            return SF_INVALID;
        }
        if (!s.suspend()) return SF_STATE;
        // Even identical offsets may now refer to another engine or segment.
        s.native->relocateTelemetry(state);
        if (s.native->offset != coef || !s.native->located ||
            s.native->deliveredCoefOffset != coef ||
            s.native->deliveredCoefGen != s.native->bindingGeneration) {
            s.native->coefsDirty = true;
        }
        s.native->offset = coef;
        s.native->clearCoefBackoff();
        s.native->located = true;
        return WP_SetProcessActive(key, true);
    });
}

API WP_UpdateAlg(void *key) {
    return sfproxy::withControl(key, [](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfproxy::updateAlgorithm(guard);
    });
}

API WP_UpdateAlgBuf(void *key, sfproxy::BufferDescription **out) {
    if (!sfwp::host::valid(out)) return SF_INVALID;
    *out = nullptr;
    return sfproxy::withControl(key, [out](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfproxy::snapshotPacket(guard, out);
    });
}

API WP_UpdatePar(void *key, uint32_t index, int state, sfproxy::BufferDescription **out) {
    if (!sfwp::host::valid(out)) return SF_INVALID;
    *out = nullptr;
    return sfproxy::withControl(key, [key, index, state, out](sfproxy::Control &guard, sfproxy::Slot &s) -> int {
        if (!s.valid(index) || !sfwp::controls::validState(index, state)) {
            return SF_INVALID;
        }
        double val = state;
        int rc = WP_GetPluginInfo_double(key, sfbridge::code("prfs"), &val, index);
        if (rc) return rc;
        sfwp::controls::Change change{int(index), val};
        rc = s.api().WP_GetParamState(&s.h, change.index, &change.before);
        if (rc) return rc;
        change.revision = sfwpRevision(&s.h, change.index);
        return sfproxy::snapshotPacket(guard, out, &change, 1);
    });
}

API WP_MetersResetClip(void *key, uint32_t ch) {
    return sfproxy::withControl(key, [ch](sfproxy::Control &guard, sfproxy::Slot &) -> int {
        return sfproxy::resetClipChannel(guard, ch);
    });
}

API WP_ProcessFunctionLock(void *key, bool paused) {
    return sfproxy::withSlot(key, [paused](sfproxy::Slot &s) -> int {
        if (!s.suspend()) return SF_STATE;
        int rc = s.api().WP_ProcessFunctionLock(&s.h, paused);
        if (!rc) s.native->paused = paused;
        return rc;
    });
}

// Pure SoundGrid Server architecture: Windows LV1 control shell never processes audio.
API WP_PreScan(void *, SfChannel *, int, int, char *, char *, void *, void *) {
    return SFWP_UNSUPPORTED;
}

API WP_ProcessWithInputFromAlg(void *, SfChannel *, int, int, SfChannel *, int,
                               int *done, char *, char *, void *, void *,
                               void *) {
    if (sfwp::host::valid(done)) *done = 0;
    return SFWP_UNSUPPORTED;
}

#endif // SFWP_PROXY
