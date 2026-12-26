#include "mfb/lock_policy.hpp"

#include <climits>
#include <initializer_list>
#include <iostream>
#include <string_view>
#include <vector>

using namespace mfb::lock;

namespace {

int gFailures = 0;
int gChecks   = 0;

constexpr SlotRef T(int s) { return {SlotSpace::Target, static_cast<std::uint8_t>(s)}; }
constexpr SlotRef O(int s) { return {SlotSpace::Other, static_cast<std::uint8_t>(s)}; }
constexpr Model M(MarkerState marker, bool templates = false, bool ready = true, int size = 19) {
    return {marker, static_cast<std::uint8_t>(size), templates, ready};
}

RequestAction act(RequestKind k, SlotRef src, SlotRef dst, bool cursor = false, int amount = 64) {
    return {k, true, src, dst, cursor, static_cast<std::uint16_t>(amount)};
}
RequestAction unknown() { return {RequestKind::Other, false, {}, {}, false, 0}; }
Request req(std::initializer_list<RequestAction> actions) { return Request{std::vector<RequestAction>(actions)}; }

Decision eval(Model const& m, std::vector<Request> const& batch) {
    return evaluateBatch(m, std::span<Request const>(batch));
}
Decision eval(Model const& m, Request const& r) { return eval(m, std::vector<Request>{r}); }
Decision one(Model const& m, RequestAction const& a) { return eval(m, req({a})); }

void check(std::string_view name, bool ok) {
    ++gChecks;
    if (!ok) {
        ++gFailures;
        std::cout << "FAIL " << name << '\n';
    }
}
void expect(std::string_view name, Decision got, Decision want) {
    ++gChecks;
    if (got != want) {
        ++gFailures;
        std::cout << "FAIL " << name << " got=" << static_cast<int>(got)
                  << " want=" << static_cast<int>(want) << '\n';
    }
}

void testMarkerMapping() {
    check("constant block id", kCrafterTypeId == "mineblyat:enhanced_crafter");
    check("constant lock icon", kLockRequestItem == "mineblyat:ec_lock");
    check("constant unlock icon", kUnlockRequestItem == "mineblyat:ec_unlock");
    check("constant hb objective", kHeartbeatObjective == "mfbctl_hb");
    check("constant ack objective", kAckObjective == "mfbctl_bp");
    check("constant req objective", kRequestObjective == "mfbctl_req");
    check("ec_lock is unlocked state", markerFromItem("mineblyat:ec_lock", 1) == MarkerState::Unlocked);
    check("ec_unlock is locked state", markerFromItem("mineblyat:ec_unlock", 1) == MarkerState::Locked);
    check("barrier is invalid", markerFromItem("minecraft:barrier", 1) == MarkerState::Invalid);
    check("lime dye is invalid", markerFromItem("minecraft:lime_dye", 1) == MarkerState::Invalid);
    check("wrong count zero invalid", markerFromItem("mineblyat:ec_lock", 0) == MarkerState::Invalid);
    check("wrong count two invalid", markerFromItem("mineblyat:ec_unlock", 2) == MarkerState::Invalid);
    check("empty type invalid", markerFromItem("", 1) == MarkerState::Invalid);
}

void testMalformedAndAtomicBatch() {
    auto const U = M(MarkerState::Unlocked);
    expect("empty batch", eval(U, std::vector<Request>{}), Decision::Reject);
    expect("empty request actions rejected", eval(U, req({})), Decision::Reject);
    expect("unknown action rejected", one(U, unknown()), Decision::Reject);
    expect("known kind without slots rejected", one(U, {RequestKind::Take, false, {}, {}, false, 1}), Decision::Reject);
    check("slot18 layout rejected", eval(M(MarkerState::Unlocked, false, true, 18), req({act(RequestKind::Take, T(0), O(0))})) == Decision::Reject);
    check("slot20 layout rejected", eval(M(MarkerState::Unlocked, false, true, 20), req({act(RequestKind::Take, T(18), O(0), true, 1)})) == Decision::Reject);
    check("slot0 layout rejected", eval(M(MarkerState::Unlocked, false, true, 0), req({act(RequestKind::Take, O(0), O(1))})) == Decision::Reject);
    expect("invalid marker rejects unrelated other move", one(M(MarkerState::Invalid), act(RequestKind::Place, O(5), O(9), true)), Decision::Reject);
    expect("invalid marker rejects production", one(M(MarkerState::Invalid), act(RequestKind::Place, O(0), T(0))), Decision::Reject);
    expect("invalid marker rejects toggle", one(M(MarkerState::Invalid), act(RequestKind::Take, T(18), O(0), true, 1)), Decision::Reject);
    expect("target slot19 rejected", one(U, act(RequestKind::Take, T(19), O(0))), Decision::Reject);
    expect("target slot255 rejected", one(U, act(RequestKind::Place, O(0), T(255))), Decision::Reject);
    expect("unknown mixed into safe request rejected", eval(U, req({act(RequestKind::Take, O(0), O(1)), unknown()})), Decision::Reject);

    // A valid prefix must not authorize the packet when a later request is unsafe.
    expect("batch safe then production place with templates rejected",
           eval(M(MarkerState::Unlocked, true), std::vector<Request>{req({act(RequestKind::Take, O(0), O(1))}), req({act(RequestKind::Place, O(1), T(0))})}),
           Decision::Reject);
    expect("single request safe then unsafe target rejected",
           eval(U, req({act(RequestKind::Take, O(0), O(1)), act(RequestKind::Take, T(4), T(10))})), Decision::Reject);
    expect("misleading dstIsCursor on ordinary target transfer fail-safe",
           one(U, act(RequestKind::Take, T(18), T(10), true, 1)), Decision::Reject);
    expect("plain other click is not toggle",
           one(U, act(RequestKind::Take, O(4), O(0), true, 1)), Decision::Allow);
}

void testTemplateAndProductionProtection() {
    auto const U = M(MarkerState::Unlocked);
    auto const L = M(MarkerState::Locked);
    auto const UWithTemplate = M(MarkerState::Unlocked, true);
    auto const LWithTemplate = M(MarkerState::Locked, true);
    auto const LNoTemplate = M(MarkerState::Locked, false);

    // Last production slot is 8, first template slot is 9.
    expect("unlocked production take 0 allowed", one(U, act(RequestKind::Take, T(0), O(0), true)), Decision::Allow);
    expect("unlocked production place 8 allowed", one(U, act(RequestKind::Place, O(0), T(8), true, 1)), Decision::Allow);
    expect("unlocked production swap allowed", one(U, act(RequestKind::Swap, O(0), T(4), true)), Decision::Allow);
    expect("unlocked production drop allowed", one(U, act(RequestKind::Drop, T(0), O(0), false, 1)), Decision::Allow);
    expect("unlocked production destroy allowed", one(U, act(RequestKind::Destroy, T(0), T(0), false, 1)), Decision::Allow);
    expect("unlocked production consume allowed", one(U, act(RequestKind::Consume, T(8), T(8), false, 1)), Decision::Allow);

    for (int slot : {0, 4, 8}) {
        auto const s = T(slot);
        expect("icon unlocked but templates present blocks take",
               one(UWithTemplate, act(RequestKind::Take, s, O(0), true)), Decision::Reject);
        expect("icon unlocked but templates present blocks place",
               one(UWithTemplate, act(RequestKind::Place, O(0), s, true)), Decision::Reject);
        expect("icon unlocked but templates present blocks swap",
               one(UWithTemplate, act(RequestKind::Swap, O(0), s, true)), Decision::Reject);
        expect("icon unlocked but templates present blocks drop",
               one(UWithTemplate, act(RequestKind::Drop, s, O(0), false, 1)), Decision::Reject);
        expect("icon unlocked but templates present blocks destroy",
               one(UWithTemplate, act(RequestKind::Destroy, s, s, false, 1)), Decision::Reject);
        expect("icon unlocked but templates present blocks consume",
               one(UWithTemplate, act(RequestKind::Consume, s, s, false, 1)), Decision::Reject);
    }
    expect("locked no-template still blocks production take", one(LNoTemplate, act(RequestKind::Take, T(0), O(0), true)), Decision::Reject);
    expect("locked no-template still blocks production place", one(LNoTemplate, act(RequestKind::Place, O(0), T(8), true)), Decision::Reject);
    expect("locked with-template blocks production", one(LWithTemplate, act(RequestKind::Take, T(1), O(0), true)), Decision::Reject);
    expect("locked no-template permits other-only moves", one(LNoTemplate, act(RequestKind::Take, O(1), O(2))), Decision::Allow);
    expect("templates present permits other-only moves", one(UWithTemplate, act(RequestKind::Place, O(2), O(3))), Decision::Allow);

    // A batch of ordinary production operations is allowed only if none is blocked.
    expect("batch ordinary allowed without templates",
           eval(U, std::vector<Request>{req({act(RequestKind::Take, T(0), O(0), true)}), req({act(RequestKind::Place, O(0), T(7), true)})}),
           Decision::Allow);
    expect("batch partially unsafe production rejected whole",
           eval(UWithTemplate, std::vector<Request>{req({act(RequestKind::Take, O(0), O(1))}), req({act(RequestKind::Take, T(7), O(0), true)})}),
           Decision::Reject);
}

void testHiddenSlots() {
    auto const U = M(MarkerState::Unlocked);
    auto const L = M(MarkerState::Locked);
    for (int slot = kTemplateFirst; slot <= kTemplateLast; ++slot) {
        auto const s = T(slot);
        expect("hidden take", one(U, act(RequestKind::Take, s, O(0), true)), Decision::Reject);
        expect("hidden place", one(U, act(RequestKind::Place, O(0), s, true)), Decision::Reject);
        expect("hidden swap", one(U, act(RequestKind::Swap, O(0), s, true)), Decision::Reject);
        expect("hidden drop", one(L, act(RequestKind::Drop, s, s, false, 1)), Decision::Reject);
        expect("hidden destroy", one(L, act(RequestKind::Destroy, s, s, false, 1)), Decision::Reject);
        expect("hidden consume", one(L, act(RequestKind::Consume, s, s, false, 1)), Decision::Reject);
        expect("hidden reject even templates flag false", one(U, act(RequestKind::Take, s, O(1))), Decision::Reject);
    }
    expect("mixed visible production then hidden target rejected", one(U, act(RequestKind::Take, T(3), T(10))), Decision::Reject);
    expect("mixed hidden source then visible production rejected", one(U, act(RequestKind::Swap, T(10), T(0))), Decision::Reject);
}

void testControlGesture() {
    auto const UReady = M(MarkerState::Unlocked, false, true);
    auto const LReady = M(MarkerState::Locked, true, true);
    auto const UNotReady = M(MarkerState::Unlocked, false, false);
    auto const LNotReady = M(MarkerState::Locked, true, false);
    auto const click = act(RequestKind::Take, T(18), O(0), true, 1);

    expect("unlocked plain click signals toggle", one(UReady, click), Decision::Toggle);
    expect("locked plain click signals toggle", one(LReady, click), Decision::Toggle);
    expect("unready handshake rejects click no toggle", one(UNotReady, click), Decision::Reject);
    expect("unready handshake with templates rejects click", one(LNotReady, click), Decision::Reject);

    expect("amount zero rejected", one(UReady, act(RequestKind::Take, T(18), O(0), true, 0)), Decision::Reject);
    expect("amount two rejected", one(UReady, act(RequestKind::Take, T(18), O(0), true, 2)), Decision::Reject);
    expect("bulk amount 64 rejected", one(UReady, act(RequestKind::Take, T(18), O(0), true, 64)), Decision::Reject);
    expect("not cursor rejected", one(UReady, act(RequestKind::Take, T(18), O(2), false, 1)), Decision::Reject);
    expect("place onto control rejected", one(UReady, act(RequestKind::Place, O(0), T(18), true, 1)), Decision::Reject);
    expect("swap control rejected", one(UReady, act(RequestKind::Swap, O(0), T(18), true, 1)), Decision::Reject);
    expect("drop control rejected", one(UReady, act(RequestKind::Drop, T(18), T(18), false, 1)), Decision::Reject);
    expect("destroy control rejected", one(UReady, act(RequestKind::Destroy, T(18), T(18), false, 1)), Decision::Reject);
    expect("consume control rejected", one(UReady, act(RequestKind::Consume, T(18), T(18), false, 1)), Decision::Reject);
    expect("take control into target rejected", one(UReady, act(RequestKind::Take, T(18), T(0), false, 1)), Decision::Reject);
    expect("swap control and production rejected", one(UReady, act(RequestKind::Swap, T(18), T(0), false, 1)), Decision::Reject);
    expect("duplicate control slots in swap rejected", one(UReady, act(RequestKind::Swap, T(18), T(18), false, 1)), Decision::Reject);

    // One signal per packet only; any additional action suppresses the signal
    // and rejects even harmless other-container work.
    expect("click plus other move same request rejected", eval(UReady, req({click, act(RequestKind::Take, O(1), O(2))})), Decision::Reject);
    expect("click plus production move same request rejected", eval(UReady, req({click, act(RequestKind::Take, T(0), O(0), true)})), Decision::Reject);
    expect("production then click same request rejected", eval(UReady, req({act(RequestKind::Take, T(0), O(0), true), click})), Decision::Reject);
    expect("click plus hidden read same request rejected", eval(UReady, req({click, act(RequestKind::Take, T(12), O(2))})), Decision::Reject);
    expect("two clicks in same request rejected", eval(UReady, req({click, click})), Decision::Reject);
    expect("click plus other-only second request rejected", eval(UReady, std::vector<Request>{req({click}), req({act(RequestKind::Take, O(0), O(1))})}), Decision::Reject);
    expect("click plus production second request rejected", eval(UReady, std::vector<Request>{req({click}), req({act(RequestKind::Take, T(0), O(0), true)})}), Decision::Reject);
    expect("other-only then click rejected", eval(UReady, std::vector<Request>{req({act(RequestKind::Take, O(0), O(1))}), req({click})}), Decision::Reject);
    expect("two click requests rejected", eval(UReady, std::vector<Request>{req({click}), req({click})}), Decision::Reject);
    expect("click with unknown added rejected", eval(UReady, req({click, unknown()})), Decision::Reject);
}

void testHeartbeat() {
    HeartbeatSequence a(41), b(42);
    check("nonzero initial", a.current() > 0 && a.current() <= kHeartbeatMaximum);
    check("startup distinct sequence", a.current() != b.current());
    int const a0 = a.current();
    check("advance changes positive", a.advance() == a0 + 1 && a.current() > 0);
    HeartbeatSequence wrap(static_cast<std::uint64_t>(kHeartbeatMaximum - 1));
    check("normalized to maximum", wrap.current() == kHeartbeatMaximum);
    check("wrap skips zero", wrap.advance() == 1);
    HeartbeatSequence zero(0);
    check("zero entropy maps to nonzero", zero.current() == 1 && zero.advance() == 2);

    HeartbeatScheduler s(9001);
    check("scheduler initially disarmed", !s.armed() && s.lastEmitted() == 0);
    for (int i = 0; i < 60; ++i) {
        check("disarmed emits nothing", !s.onTick().has_value());
    }
    s.arm();
    int emitted = 0;
    int first   = 0;
    int last    = 0;
    for (int tick = 1; tick <= 100; ++tick) {
        auto const v = s.onTick();
        if (tick < kHeartbeatPeriodTicks) {
            check("scheduler waits 20 ticks before first emit", !v.has_value());
        } else if (tick == 20 || tick == 40 || tick == 60 || tick == 80 || tick == 100) {
            check("scheduler emits every 20 ticks", v.has_value() && *v > 0);
            if (v) {
                if (!first) {
                    first = *v;
                }
                if (last) {
                    check("emission changes", *v != last);
                }
                last = *v;
                ++emitted;
            }
        } else {
            check("scheduler quiet between periods", !v.has_value());
        }
    }
    check("five emissions in 100 ticks", emitted == 5 && first > 0 && s.lastEmitted() == last);
    HeartbeatScheduler other(9002);
    other.arm();
    std::optional<int> o;
    for (int i = 0; i < 20; ++i) {
        o = other.onTick();
    }
    check("different startup entropy different first emit", o.has_value() && *o != first);
    s.disarm();
    check("disarm emits nothing", !s.armed() && !s.onTick().has_value() && s.lastEmitted() == 0);
}

void testPlayerLink() {
    PlayerLink link{};
    check("fresh link not ready", !readyForRequest(link, 0));
    onHeartbeatSent(link, 100, 0);
    check("sent without ack not ready", !readyForRequest(link, 0));
    check("wrong ack rejected", !observeAck(link, 100, 99, 1) && !readyForRequest(link, 1));
    check("ack of old seq rejected after new send", !observeAck(link, 101, 100, 1));
    check("matching ack observed", observeAck(link, 100, 100, 2) && readyForRequest(link, 2));
    check("ready at 45 tick boundary", readyForRequest(link, 47));
    check("stale after 46 ticks", !readyForRequest(link, 48));
    check("negative/backwards tick not ready", !readyForRequest(link, 1));
    onHeartbeatSent(link, 101, 10);
    check("new heartbeat invalidates old ack immediately", !readyForRequest(link, 10));
    check("ack matching new heartbeat ready", observeAck(link, 101, 101, 10) && readyForRequest(link, 10));
    onHeartbeatSent(link, 0, 11);
    check("invalid sent value ignored keeps prior", link.sentHeartbeat == 101);
    PlayerLink linkB{};
    onHeartbeatSent(linkB, 101, 0);
    check("independent per-player ack", !readyForRequest(linkB, 1));
}

void testRequestCounter() {
    check("request 0 -> 1", nextRequestValue(0) == 1);
    check("request -3 -> 1", nextRequestValue(-3) == 1);
    check("request 7 -> 8", nextRequestValue(7) == 8);
    check("request INT_MAX -> 1", nextRequestValue(INT_MAX) == 1);
    check("request maximum -> 1", nextRequestValue(kHeartbeatMaximum) == 1);
    check("request max-1 -> max", nextRequestValue(kHeartbeatMaximum - 1) == kHeartbeatMaximum);
}

} // namespace

int main() {
    testMarkerMapping();
    testMalformedAndAtomicBatch();
    testTemplateAndProductionProtection();
    testHiddenSlots();
    testControlGesture();
    testHeartbeat();
    testPlayerLink();
    testRequestCounter();
    std::cout << "RESULT checks=" << gChecks << " failures=" << gFailures << '\n';
    return gFailures == 0 ? 0 : 1;
}

