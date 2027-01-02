#pragma once
#include "native/wsg_cue_link.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace sfwp {

enum class CueLinkRole : uint32_t { Disabled, Sender, Receiver };
enum class CueLinkState : uint32_t { Idle, Active, Superseded, Invalid };

// Control plane only. Both writers use the reserved words as independent
// millisecond leases. A writer stalled for 50 ms is assumed dead.
class CueLinkBus {
    using Block = WsgCueLinkSharedBlock;
    static_assert(offsetof(Block, sender_reserved) == 68 && offsetof(Block, receiver_reserved) == 36);
    static_assert(offsetof(Block, tail_reserved) == 156 && sizeof(WsgCueLinkPayload) % 4 == 0);
    struct Attachment {
        Block *block = nullptr;
#ifdef _WIN32
        HANDLE mapping = nullptr;
#endif
        CueLinkRole role = CueLinkRole::Disabled;
        uint64_t sender = 0;
        uint32_t pid = 0;
    } link_;

    // The wire record is a C POD. Use atomics on its existing aligned fields
    // (including 32-bit payload words) without changing their layout.
    template<class T> static T load(T &v) noexcept {
#ifdef _MSC_VER
        if constexpr (sizeof(T) == 4) return InterlockedCompareExchange(reinterpret_cast<LONG *>(&v), 0, 0);
        else return InterlockedCompareExchange64(reinterpret_cast<LONG64 *>(&v), 0, 0);
#else
        return __atomic_load_n(&v, __ATOMIC_ACQUIRE);
#endif
    }
    template<class T> static void store(T &v, T x) noexcept {
#ifdef _MSC_VER
        if constexpr (sizeof(T) == 4) InterlockedExchange(reinterpret_cast<LONG *>(&v), x);
        else InterlockedExchange64(reinterpret_cast<LONG64 *>(&v), x);
#else
        __atomic_store_n(&v, x, __ATOMIC_RELEASE);
#endif
    }
    static bool cas(uint32_t &v, uint32_t from, uint32_t to) noexcept {
#ifdef _MSC_VER
        return uint32_t(InterlockedCompareExchange(reinterpret_cast<LONG *>(&v), to, from)) == from;
#else
        return __atomic_compare_exchange_n(&v, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#endif
    }
    bool uninitialized() const noexcept {
        Block *p = link_.block;
        return p && load(p->magic) == 0u;
    }
    bool valid() const noexcept {
        Block *p = link_.block;
        return p && load(p->magic) == WSG_CUE_LINK_MAGIC && load(p->version) == WSG_CUE_LINK_VERSION;
    }
    struct Writer {
        uint32_t &seq, &commit, &stamp;
        uint32_t held = 0, odd = 0, even = 0;

        bool begin(uint64_t now, bool repair = true) noexcept {
            // Claim the timestamp first. A crash before acquiring seq is also
            // recoverable. Reject a future stamp across millisecond rollover.
            held = uint32_t(now) ? uint32_t(now) : UINT32_MAX;
            const uint32_t old = load(stamp), age = held - old;
            if (old && (age < 50 || age >= 0x80000000u)) return false;
            if (!cas(stamp, old, held)) return false;
            const uint32_t cur = load(seq);
            if (load(stamp) != held) return false;
            if (cur & 1u) {
                if (!old) return false; // First observation starts the timer.
                if (!repair) { cas(stamp, held, old); return false; }
                odd = cur ^ 0x80000000u; // Never make a partial payload even.
            } else odd = cur | 1u;
            even = wsg_cue_link_next_even_seq(cur & ~1u);
            if (cas(seq, cur, odd)) return true;
            cas(stamp, held, 0);
            return false;
        }
        bool owns() const noexcept { return load(seq) == odd && load(stamp) == held; }
        template<class T> bool put(T &field, T value) const noexcept {
            if (!owns()) return false;
            store(field, value);
            return true;
        }
        bool finish() noexcept {
            if (!put(commit, even) || !owns() || !cas(seq, odd, even)) return false;
            cas(stamp, held, 0);
            return true;
        }
    };

    static constexpr uint64_t kReceiverHbMask = 0x0000FFFFFFFFFFFFull;
    static uint16_t receiverDigest(uint32_t pid, uint64_t id, uint64_t hb48) noexcept {
        uint32_t hash = 2166136261u;
        auto mix = [&](const void *p, size_t n) noexcept {
            const auto *bytes = static_cast<const unsigned char *>(p);
            for (size_t i = 0; i < n; ++i) hash = (hash ^ bytes[i]) * 16777619u;
        };
        mix(&pid, sizeof(pid));
        mix(&id, sizeof(id));
        mix(&hb48, sizeof(hb48));
        return uint16_t(((hash >> 16) ^ (hash & 0xffffu)) | 0x8000u);
    }
    static uint64_t packReceiverHeartbeat(uint32_t pid, uint64_t id, uint64_t now) noexcept {
        const uint64_t hb48 = now & kReceiverHbMask;
        return hb48 | (uint64_t(receiverDigest(pid, id, hb48)) << 48);
    }
    // A preempted writer can still land one store between owns() and store().
    // Digest the private command, never the potentially contaminated shared copy.
    static uint32_t payloadDigest(const WsgCueLinkPayload &payload) noexcept {
        const auto *bytes = reinterpret_cast<const unsigned char *>(&payload);
        uint32_t hash = 2166136261u;
        for (size_t i = 0; i < sizeof(payload); ++i) hash = (hash ^ bytes[i]) * 16777619u;
        return hash | 1u; // Zero is reserved for wsg_cue_link_block_init().
    }
    static bool payloadCopy(WsgCueLinkPayload &shared, WsgCueLinkPayload &local,
                            const Writer *writer) noexcept {
#if defined(__GNUC__) || defined(__clang__)
        using Word = uint32_t __attribute__((__may_alias__));
#else
        using Word = uint32_t;
#endif
        auto *wire = reinterpret_cast<unsigned char *>(&shared);
        auto *bytes = reinterpret_cast<unsigned char *>(&local);
        for (size_t i = 0; i < sizeof(local); i += sizeof(Word)) {
            auto &word = *reinterpret_cast<Word *>(wire + i);
            uint32_t value;
            if (writer) {
                std::memcpy(&value, bytes + i, sizeof(value));
                if (!writer->put(word, value)) return false;
            } else {
                value = load(word);
                std::memcpy(bytes + i, &value, sizeof(value));
            }
        }
        return true;
    }
    bool snapshot(Block &dst, bool receiver) const noexcept {
        auto &b = *link_.block;
        auto &seq = receiver ? b.receiver_seq : b.seq;
        auto &commit = receiver ? b.receiver_seq_commit : b.seq_commit;
        for (int i = 0; i < 4; ++i) {
            uint32_t s = load(seq);
            if (!s || (s & 1u)) continue;
            if (receiver) {
                dst.receiver_pid = load(b.receiver_pid);
                dst.receiver_instance_id = load(b.receiver_instance_id);
                dst.receiver_heartbeat_ms = load(b.receiver_heartbeat_ms);
            } else {
                dst.sender_pid = load(b.sender_pid);
                dst.sender_instance_id = load(b.sender_instance_id);
                dst.sender_heartbeat_ms = load(b.sender_heartbeat_ms);
                dst.lease_ms = load(b.lease_ms);
                payloadCopy(b.payload, dst.payload, nullptr);
                dst.tail_reserved = load(b.tail_reserved);
            }
            if (load(commit) != s || load(seq) != s) continue;
            if (receiver) {
                const uint64_t rawHb = dst.receiver_heartbeat_ms;
                if (!rawHb && !dst.receiver_pid && !dst.receiver_instance_id) return true;
                const uint16_t tag = uint16_t(rawHb >> 48);
                const uint64_t hb48 = rawHb & kReceiverHbMask;
                if (tag && tag == receiverDigest(dst.receiver_pid, dst.receiver_instance_id, hb48)) {
                    dst.receiver_heartbeat_ms = hb48;
                    return true;
                }
                return false;
            }
            if (dst.tail_reserved) {
                if (dst.tail_reserved == payloadDigest(dst.payload)) return true;
            } else if (s == 2 && !dst.sender_heartbeat_ms) {
                const WsgCueLinkPayload empty{};
                if (std::memcmp(&dst.payload, &empty, sizeof(empty)) == 0) return true;
            }
        }
        return false;
    }
    // Only a full publish may repair the sender slot. Zero lease here means
    // release: check ownership under the same lock before clearing a command.
    bool writeSender(uint64_t id, WsgCueLinkPayload payload, uint64_t now, uint32_t lease, uint32_t pid) noexcept {
        payload.source_label[WSG_CUE_LINK_LABEL_CAPACITY - 1] = 0;
        payload.reserved0 = 0;
        if (!valid() || !id || !wsg_cue_link_payload_is_valid(&payload)) return false;
        if (lease > WSG_CUE_LINK_MAX_LEASE_MS) lease = WSG_CUE_LINK_MAX_LEASE_MS;
        auto &b = *link_.block;
        if (!now) now = nowMs();
        if (!pid) pid = currentPid();
        Writer writer{b.seq, b.seq_commit, b.sender_reserved};
        if (!writer.begin(now, lease != 0)) return false;
        if (!lease && (load(b.sender_pid) != pid || load(b.sender_instance_id) != id)) {
            if (writer.owns() && cas(b.seq, writer.odd, writer.odd - 1)) cas(b.sender_reserved, writer.held, 0);
            return false;
        }
        if (!writer.put(b.sender_pid, pid) || !writer.put(b.sender_instance_id, id) ||
            !writer.put(b.sender_heartbeat_ms, now) || (lease && !writer.put(b.lease_ms, lease)) ||
            !payloadCopy(b.payload, payload, &writer) || !writer.put(b.tail_reserved, payloadDigest(payload)) ||
            !writer.finish()) return false;
        link_.sender = payload.active ? id : 0;
        link_.pid = pid;
        return true;
    }
public:
    CueLinkBus() noexcept = default;
    ~CueLinkBus() noexcept { close(); }
    CueLinkBus(CueLinkBus &&other) noexcept : link_(std::exchange(other.link_, {})) {}
    CueLinkBus &operator=(CueLinkBus &&other) noexcept {
        if (this != &other) {
            close();
            link_ = std::exchange(other.link_, {});
        }
        return *this;
    }
#ifdef _WIN32
    static uint64_t nowMs() noexcept { return GetTickCount64(); }
    static uint32_t currentPid() noexcept { return GetCurrentProcessId(); }
#else
    static uint64_t nowMs() noexcept {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    static uint32_t currentPid() noexcept { return static_cast<uint32_t>(getpid()); }
#endif
    bool openAttached(Block *b) noexcept { close(); link_.block = b; return isOpen(); }
    bool open([[maybe_unused]] const char *scope = nullptr) noexcept {
        close();
#ifdef _WIN32
        if (scope && std::strspn(scope, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-.")
                     != std::strlen(scope)) return false;
        char name[128];
        int len = (scope && *scope)
            ? std::snprintf(name, sizeof name, "Local\\OpenWSG_CueLink_v1_%s", scope)
            : std::snprintf(name, sizeof name, "Local\\OpenWSG_CueLink_v1_pid%lu",
                            static_cast<unsigned long>(currentPid()));
        if (len < 0 || size_t(len) >= sizeof name) return false;
        link_.mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Block), name);
        if (!link_.mapping) return false;
        bool created = GetLastError() != ERROR_ALREADY_EXISTS;
        link_.block = static_cast<Block *>(MapViewOfFile(link_.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Block)));
        if (!link_.block) { close(); return false; }
        if (created) wsg_cue_link_block_init(link_.block);
#endif
        return isOpen();
    }
    void close() noexcept {
        if (link_.sender && link_.role == CueLinkRole::Sender) release(link_.sender, nowMs(), link_.pid);
#ifdef _WIN32
        if (link_.mapping) {
            if (link_.block) UnmapViewOfFile(link_.block);
            CloseHandle(link_.mapping);
        }
#endif
        link_ = {};
    }
    bool isOpen() const noexcept { return link_.block != nullptr; }
    void setRole(CueLinkRole r) noexcept { link_.role = r; }
    CueLinkRole role() const noexcept { return link_.role; }

    bool heartbeatReceiver(uint64_t id, uint64_t now = 0, uint32_t pid = 0) noexcept {
        if (!id || !valid()) return false;
        auto &b = *link_.block;
        if (!now) now = nowMs();
        const uint32_t rxPid = pid ? pid : currentPid();
        Writer writer{b.receiver_seq, b.receiver_seq_commit, b.receiver_reserved};
        if (!writer.begin(now)) return false;
        return writer.put(b.receiver_pid, rxPid) &&
               writer.put(b.receiver_instance_id, id) &&
               writer.put(b.receiver_heartbeat_ms, packReceiverHeartbeat(rxPid, id, now)) &&
               writer.finish();
    }
    bool publish(uint64_t id, const WsgCueLinkPayload &command, uint64_t now = 0,
                 uint32_t lease = WSG_CUE_LINK_DEFAULT_LEASE_MS, uint32_t pid = 0) noexcept {
        if (!lease) return false;
        const uint32_t clamped = lease > WSG_CUE_LINK_MAX_LEASE_MS ? uint32_t(WSG_CUE_LINK_MAX_LEASE_MS) : lease;
        return writeSender(id, command, now, clamped, pid);
    }
    bool release(uint64_t id, uint64_t now = 0, uint32_t pid = 0) noexcept {
        return writeSender(id, {}, now, 0, pid);
    }
    CueLinkState pollCommand(WsgCueLinkPayload &out, uint64_t now = 0,
                             uint64_t rx = 0, uint32_t pid = 0) noexcept {
        out = {};
        if (uninitialized()) return CueLinkState::Idle;
        Block local{};
        if (!valid() || (rx && !snapshot(local, true))) return CueLinkState::Invalid;
        if (rx && local.receiver_instance_id &&
            (local.receiver_instance_id != rx || local.receiver_pid != (pid ? pid : currentPid())))
            return CueLinkState::Superseded;
        if (!snapshot(local, false) || !wsg_cue_link_payload_is_valid(&local.payload))
            return CueLinkState::Invalid;
        if (!local.payload.active || !wsg_cue_link_is_lease_alive(now ? now : nowMs(),
                local.sender_heartbeat_ms, local.lease_ms)) return CueLinkState::Idle;
        out = local.payload;
        out.source_label[WSG_CUE_LINK_LABEL_CAPACITY - 1] = 0;
        return CueLinkState::Active;
    }
    bool isReceiverOnline(uint64_t now = 0,
                          uint32_t timeout = WSG_CUE_LINK_DEFAULT_RECEIVER_TIMEOUT_MS) const noexcept {
        Block local{};
        return valid() && snapshot(local, true) && local.receiver_instance_id &&
            wsg_cue_link_is_lease_alive(now ? now : nowMs(), local.receiver_heartbeat_ms, timeout);
    }
    bool isReceiverAlive(uint64_t now = 0,
                         uint32_t timeoutMs = WSG_CUE_LINK_DEFAULT_RECEIVER_TIMEOUT_MS) const noexcept {
        if (!valid()) return false;
        const uint64_t t = now ? now : nowMs();
        Block local{};
        if (snapshot(local, true)) {
            return local.receiver_instance_id != 0 &&
                   wsg_cue_link_is_lease_alive(t, local.receiver_heartbeat_ms, timeoutMs);
        }
        auto &b = *link_.block;
        if ((load(b.receiver_seq) & 1u) != 0u) {
            const uint32_t held = uint32_t(t) ? uint32_t(t) : UINT32_MAX;
            const uint32_t stamp = load(b.receiver_reserved);
            if (stamp != 0u && (held - stamp) < 50u) return true;
        }
        return false;
    }
    bool isReceiverSuperseded(uint64_t id, uint32_t pid = 0) const noexcept {
        Block local{};
        return id && valid() && snapshot(local, true) && local.receiver_instance_id &&
            (local.receiver_instance_id != id || local.receiver_pid != (pid ? pid : currentPid()));
    }
    bool isSenderSuperseded(uint64_t id, uint64_t now = 0, uint32_t pid = 0) const noexcept {
        if (!id || !valid()) return false;
        Block local{};
        if (!snapshot(local, false) || !wsg_cue_link_payload_is_valid(&local.payload)) return false;
        if (!local.payload.active || !wsg_cue_link_is_lease_alive(now ? now : nowMs(),
                local.sender_heartbeat_ms, local.lease_ms)) return false;
        const uint32_t selfPid = pid ? pid : currentPid();
        return local.sender_instance_id != 0 &&
               (local.sender_instance_id != id || local.sender_pid != selfPid);
    }
};
} // namespace sfwp
