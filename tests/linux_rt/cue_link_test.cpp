#include "sfwp/cue_link.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#define CHECK(cond, msg) do { if (!(cond)) { std::fprintf(stderr, "FAIL: %s\n", msg); return 1; } } while (0)

int main() {
    WsgCueLinkSharedBlock shm{};
    wsg_cue_link_block_init(&shm);

    sfwp::CueLinkBus sender, listenerA, listenerB;
    CHECK(sender.openAttached(&shm), "sender attach");
    CHECK(listenerA.openAttached(&shm), "listenerA attach");
    CHECK(listenerB.openAttached(&shm), "listenerB attach");
    sender.setRole(sfwp::CueLinkRole::Sender);
    listenerA.setRole(sfwp::CueLinkRole::Receiver);
    listenerB.setRole(sfwp::CueLinkRole::Receiver);

    // The initial empty slot has no digest. An inactive but nonempty one is not initial.
    WsgCueLinkPayload rx{};
    CHECK(!shm.tail_reserved && listenerA.pollCommand(rx, 900u) == sfwp::CueLinkState::Idle,
          "initial empty slot");
    shm.payload.hz = 1000.0f;
    CHECK(listenerA.pollCommand(rx, 900u) == sfwp::CueLinkState::Invalid, "nonempty inactive slot without digest");
    shm.payload.hz = 0.0f;

    // 1. Listener A registers heartbeat; sender sees receiver online
    CHECK(listenerA.heartbeatReceiver(101u, 1000u, 5001u), "listenerA heartbeat");
    CHECK(sender.isReceiverOnline(1200u), "receiver online within timeout");
    CHECK(!sender.isReceiverOnline(3000u), "receiver offline after timeout");

    // 2. Cross-plugin sender publishes Band Solo cue -> Listener A receives exact payload
    WsgCueLinkPayload tx{};
    wsg_cue_link_payload_init(&tx);
    tx.active = 1u;
    tx.mode = WSG_CUE_MODE_BAND_SOLO;
    tx.shape = 2u;
    tx.route = WSG_CUE_ROUTE_MID;
    tx.hz = 1250.0f;
    tx.q = 3.5f;
    tx.slope = 24.0f;
    tx.solo_gain_db = -3.0f;
    wsg_cue_link_set_label(&tx, "Lead Vocal EQ");
    CHECK(sender.publish(9001u, tx, 1100u, 500u, 5001u), "sender publish");

    const uint32_t digest = shm.tail_reserved;
    CHECK(digest != 0, "published payload has a digest");
    CHECK(listenerA.pollCommand(rx, 1300u, 101u, 5001u) == sfwp::CueLinkState::Active, "listenerA active");
    CHECK(rx.mode == WSG_CUE_MODE_BAND_SOLO && rx.hz == 1250.0f && rx.q == 3.5f, "payload fidelity");
    CHECK(std::strcmp(rx.source_label, "Lead Vocal EQ") == 0, "source label");

    shm.tail_reserved = 0;
    CHECK(listenerA.pollCommand(rx, 1300u) == sfwp::CueLinkState::Invalid && !rx.active && !rx.hz,
          "active command without digest");
    shm.tail_reserved = digest;
    shm.payload.active = 0;
    CHECK(listenerA.pollCommand(rx, 1300u) == sfwp::CueLinkState::Invalid, "stale active word is not Idle");
    shm.payload.active = 1;

    // 3. Another plugin instance (Listener B) claims receiver -> Listener A sees Superseded
    CHECK(listenerB.heartbeatReceiver(202u, 1350u, 5002u), "listenerB takeover");
    CHECK(shm.tail_reserved == digest, "receiver heartbeat preserves sender digest");
    CHECK(listenerA.isReceiverSuperseded(101u, 5001u), "listenerA superseded predicate");
    CHECK(listenerA.pollCommand(rx, 1400u, 101u, 5001u) == sfwp::CueLinkState::Superseded, "listenerA poll Superseded");
    CHECK(listenerB.pollCommand(rx, 1400u, 202u, 5002u) == sfwp::CueLinkState::Active, "listenerB poll Active");

    // 4. Lease expiry automatically returns receiver to Idle (safe pass-through)
    CHECK(listenerB.pollCommand(rx, 1700u, 202u, 5002u) == sfwp::CueLinkState::Idle, "lease expiry -> Idle");

    // 5. Renew lease, verify non-owner cannot release, owner release returns Idle
    CHECK(sender.publish(9001u, tx, 2000u, 500u, 5001u), "sender renew");
    CHECK(!sender.release(9999u, 2100u, 5001u), "non-owner release rejected");
    CHECK(listenerB.pollCommand(rx, 2100u, 202u, 5002u) == sfwp::CueLinkState::Active, "still active after non-owner release");
    CHECK(sender.release(9001u, 2150u, 5001u), "owner release succeeds");
    CHECK(shm.tail_reserved != 0, "release also commits a digest");
    CHECK(listenerB.pollCommand(rx, 2200u, 202u, 5002u) == sfwp::CueLinkState::Idle, "idle after owner release");

    // 6. Invalid / NaN payload is rejected by publish
    WsgCueLinkPayload bad = tx;
    bad.hz = NAN;
    CHECK(!sender.publish(9001u, bad, 2300u, 500u, 5001u), "NaN payload rejected");

    // A sender dies after writing part of a new payload. Never expose it,
    // even when a release races with takeover across the 32-bit timer wrap.
    shm.seq = UINT32_MAX;
    shm.sender_reserved = UINT32_MAX - 30u;
    shm.payload.active = 1;
    const uint64_t retry = uint64_t(UINT32_MAX) + 20;
    rx = tx;
    CHECK(listenerB.pollCommand(rx, retry) == sfwp::CueLinkState::Invalid && !rx.active && !rx.hz, "torn sender");
    CHECK(!sender.publish(9001u, tx, retry - 1), "49ms: still owned");
    CHECK(!sender.release(9001u, retry, 5001u), "release cannot commit a partial publish");
    CHECK(sender.publish(9001u, tx, retry), "50ms: heal sender");
    CHECK(shm.seq == 2 && shm.seq_commit == 2 && !shm.sender_reserved, "sender commit wrap");

    // A legacy odd lock has no timestamp; first observation starts the timer.
    shm.receiver_seq = 3;
    CHECK(!listenerA.heartbeatReceiver(101u, retry), "start recovery timer");
    CHECK(!listenerA.heartbeatReceiver(101u, retry + 49), "receiver lock not stale");
    CHECK(!sender.isReceiverOnline(retry + 49), "torn receiver");
    CHECK(listenerA.heartbeatReceiver(101u, retry + 50), "heal receiver");
    CHECK(shm.receiver_seq == 4 && shm.receiver_seq_commit == 4 && !shm.receiver_reserved, "receiver commit");
    CHECK(listenerA.pollCommand(rx, retry + 50, 101u) == sfwp::CueLinkState::Active, "sender undisturbed");
    CHECK(!std::memcmp(&rx, &tx, sizeof tx), "repaired payload");

    // A stalled writer can resume between its ownership check and one store.
    // Model that last store after takeover: the payload is valid and both seqs agree.
    shm.payload.hz = 1000.0f;
    CHECK(shm.seq == shm.seq_commit && wsg_cue_link_payload_is_valid(&shm.payload), "valid-looking mix");
    const WsgCueLinkPayload empty{};
    CHECK(listenerA.pollCommand(rx, retry + 51, 101u) == sfwp::CueLinkState::Invalid &&
          !std::memcmp(&rx, &empty, sizeof rx), "stale word rejected, output cleared");
    CHECK(sender.isReceiverOnline(retry + 51), "receiver snapshot independent of sender corruption");
    CHECK(sender.publish(9001u, tx, retry + 52), "republish after stale store");
    CHECK(listenerA.pollCommand(rx, retry + 52, 101u) == sfwp::CueLinkState::Active &&
          !std::memcmp(&rx, &tx, sizeof rx), "fresh command restores exact payload");

    sfwp::CueLinkBus moved(std::move(sender));
    CHECK(!sender.isOpen() && moved.role() == sfwp::CueLinkRole::Sender, "transfer ownership");
    moved.close();
    CHECK(listenerA.pollCommand(rx, retry + 52) == sfwp::CueLinkState::Idle, "close releases owner");

    // 7. Uninitialized magic==0 reports Idle (race-free open before creator finishes init);
    //    corrupt non-zero magic reports Invalid.
    WsgCueLinkSharedBlock zeroShm{};
    sfwp::CueLinkBus earlyRx;
    CHECK(earlyRx.openAttached(&zeroShm), "attach zeroed shm");
    CHECK(earlyRx.pollCommand(rx, 100u) == sfwp::CueLinkState::Idle, "magic==0 treated as uninitialized Idle");
    CHECK(!earlyRx.isReceiverAlive(100u) && !earlyRx.isSenderSuperseded(101u, 100u), "zeroed shm predicates false");
    zeroShm.magic = 0xdeadbeefu;
    zeroShm.version = WSG_CUE_LINK_VERSION;
    CHECK(earlyRx.pollCommand(rx, 100u) == sfwp::CueLinkState::Invalid, "corrupt magic reports Invalid");

    // 8. lease_ms hard-clamped to WSG_CUE_LINK_MAX_LEASE_MS (2000ms), isSenderSuperseded,
    //    receiver digest protection against stale preempted single-word store, and isReceiverAlive 50ms write-busy.
    wsg_cue_link_block_init(&zeroShm);
    sfwp::CueLinkBus txA, txB, rxCheck;
    CHECK(txA.openAttached(&zeroShm) && txB.openAttached(&zeroShm) && rxCheck.openAttached(&zeroShm), "reattach");
    CHECK(rxCheck.heartbeatReceiver(303u, 5000u, 7001u), "rxCheck heartbeat");
    CHECK(txA.isReceiverOnline(5100u) && txA.isReceiverAlive(5100u), "rxCheck online & alive");

    // Simulate active <50ms receiver heartbeat write in progress vs >=50ms dead writer
    const uint32_t savedRxSeq = zeroShm.receiver_seq;
    zeroShm.receiver_reserved = 5120u;
    zeroShm.receiver_seq = savedRxSeq | 1u;
    CHECK(!txA.isReceiverOnline(5140u), "isReceiverOnline false while odd");
    CHECK(txA.isReceiverAlive(5140u), "isReceiverAlive true during <50ms write-busy");
    CHECK(!txA.isReceiverAlive(5175u), "isReceiverAlive false once odd lock >=50ms stale");
    zeroShm.receiver_seq = savedRxSeq;
    zeroShm.receiver_reserved = 0u;

    // Simulate late single-word store on receiver_instance_id from preempted writer:
    // digest mismatch must reject contaminated receiver snapshot instead of spoofing Superseded.
    const uint64_t validId = zeroShm.receiver_instance_id;
    zeroShm.receiver_instance_id = 999u;
    CHECK(!rxCheck.isReceiverSuperseded(303u, 7001u), "contaminated receiver word rejected by digest");
    CHECK(rxCheck.pollCommand(rx, 5150u, 303u, 7001u) == sfwp::CueLinkState::Invalid,
          "pollCommand with rx rejects contaminated receiver slot");
    zeroShm.receiver_instance_id = validId;
    CHECK(rxCheck.pollCommand(rx, 5150u, 303u, 7001u) == sfwp::CueLinkState::Idle, "restored receiver slot valid");

    // Clamp huge lease (60000ms -> 2000ms) & verify isSenderSuperseded
    CHECK(txA.publish(8001u, tx, 6000u, 60000u, 7001u), "txA publish huge lease");
    CHECK(zeroShm.lease_ms == WSG_CUE_LINK_MAX_LEASE_MS, "lease_ms clamped to 2000ms");
    CHECK(!txA.isSenderSuperseded(8001u, 6500u, 7001u), "self sender not superseded");
    CHECK(txB.isSenderSuperseded(8002u, 6500u, 7001u), "other instance same pid sees sender superseded");
    CHECK(txB.isSenderSuperseded(8001u, 6500u, 7002u), "same instance other pid sees sender superseded");
    CHECK(rxCheck.pollCommand(rx, 8000u, 303u, 7001u) == sfwp::CueLinkState::Active, "alive at +2000ms");
    CHECK(rxCheck.pollCommand(rx, 8001u, 303u, 7001u) == sfwp::CueLinkState::Idle, "expired at +2001ms");
    CHECK(!txB.isSenderSuperseded(8002u, 8001u, 7001u), "expired sender no longer supersedes");

    std::puts("PASS: cue_link_test");
    return 0;
}
