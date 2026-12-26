#include "mfb/lock_policy.hpp"

#include <algorithm>
#include <climits>

namespace mfb::lock {
namespace {

bool isTarget(SlotRef const& s) { return s.container == SlotSpace::Target; }
bool isHidden(SlotRef const& s) {
    return isTarget(s) && s.slot >= kTemplateFirst && s.slot <= kTemplateLast;
}
bool isControl(SlotRef const& s) { return isTarget(s) && s.slot == kControlSlot; }
bool isProduction(SlotRef const& s) {
    return isTarget(s) && s.slot < kProductionSlots;
}

bool plainControlClick(RequestAction const& a) {
    return a.kind == RequestKind::Take && a.hasSlots && isControl(a.src)
        && a.dst.container == SlotSpace::Other && a.dstIsCursor && a.amount == 1;
}

} // namespace

MarkerState markerFromItem(std::string_view typeName, std::uint16_t amount) {
    if (amount != 1) {
        return MarkerState::Invalid;
    }
    if (typeName == kUnlockRequestItem) {
        return MarkerState::Locked;
    }
    if (typeName == kLockRequestItem) {
        return MarkerState::Unlocked;
    }
    return MarkerState::Invalid;
}

Decision evaluateBatch(Model const& model, std::span<Request const> batch) {
    // evaluateBatch is called only for a packet received while the player's
    // current screen targets an enhanced_crafter. Anything but the exact v150
    // physical layout/marker is rejected even if the packet looks unrelated.
    if (model.slotCount != kSlotCount || model.marker == MarkerState::Invalid || batch.empty()) {
        return Decision::Reject;
    }

    int  controlOccurrences = 0;
    bool productionTouched  = false;
    bool nativeRequestCount = true;
    for (auto const& request : batch) {
        if (request.actions.empty()) {
            nativeRequestCount = false;
        }
        for (auto const& action : request.actions) {
            if (action.kind == RequestKind::Other || !action.hasSlots) {
                nativeRequestCount = false;
                continue;
            }
            SlotRef const slots[2]{action.src, action.dst};
            for (auto const& s : slots) {
                if (!isTarget(s)) {
                    continue;
                }
                if (s.slot >= kSlotCount || isHidden(s)) {
                    return Decision::Reject;
                }
                if (isControl(s)) {
                    ++controlOccurrences;
                }
                if (isProduction(s)) {
                    productionTouched = true;
                }
            }
        }
    }
    if (!nativeRequestCount) {
        return Decision::Reject;
    }

    // Only one request containing exactly one plain Take(slot18 -> cursor, 1)
    // in the entire packet is a lock button gesture. Every mixed packet is
    // rejected without signaling and without reaching vanilla handling.
    if (controlOccurrences != 0) {
        if (controlOccurrences != 1 || batch.size() != 1 || batch[0].actions.size() != 1) {
            return Decision::Reject;
        }
        auto const& action = batch[0].actions[0];
        if (!plainControlClick(action)) {
            return Decision::Reject;
        }
        return model.handshakeReady ? Decision::Toggle : Decision::Reject;
    }

    // Any template entity physically present protects production even when the
    // marker/icon claims "unlocked". A locked marker protects it as well.
    if (productionTouched && (model.templateEntitiesPresent || model.marker == MarkerState::Locked)) {
        return Decision::Reject;
    }
    return Decision::Allow;
}

int nextRequestValue(int current) {
    if (current <= 0 || current >= kHeartbeatMaximum) {
        return 1;
    }
    return current + 1;
}

namespace {
int normalizeSeq(std::uint64_t entropy) noexcept {
    return 1 + static_cast<int>(entropy % static_cast<std::uint64_t>(kHeartbeatMaximum));
}
} // namespace

HeartbeatSequence::HeartbeatSequence(std::uint64_t startupEntropy) noexcept
    : mCurrent(normalizeSeq(startupEntropy)) {}

int HeartbeatSequence::current() const noexcept { return mCurrent; }

int HeartbeatSequence::advance() noexcept {
    if (mCurrent >= kHeartbeatMaximum) {
        mCurrent = 1;
    } else {
        ++mCurrent;
    }
    return mCurrent;
}

HeartbeatScheduler::HeartbeatScheduler(std::uint64_t startupEntropy) noexcept
    : mSequence(startupEntropy) {}

void HeartbeatScheduler::arm() noexcept {
    mArmed      = true;
    mCountdown  = kHeartbeatPeriodTicks;
    mLastEmitted = 0;
}

void HeartbeatScheduler::disarm() noexcept {
    mArmed       = false;
    mCountdown   = 0;
    mLastEmitted = 0;
}

bool HeartbeatScheduler::armed() const noexcept { return mArmed; }

std::optional<int> HeartbeatScheduler::onTick() noexcept {
    if (!mArmed) {
        return std::nullopt;
    }
    if (mCountdown > 0) {
        --mCountdown;
    }
    if (mCountdown != 0) {
        return std::nullopt;
    }
    mCountdown   = kHeartbeatPeriodTicks;
    mLastEmitted = mSequence.advance();
    return mLastEmitted;
}

int HeartbeatScheduler::lastEmitted() const noexcept { return mLastEmitted; }

void onHeartbeatSent(PlayerLink& link, int value, int nowTick) noexcept {
    if (value <= 0 || nowTick < 0) {
        return;
    }
    link.sentHeartbeat = value;
    // An acknowledgement of any older heartbeat is stale immediately.
    if (link.acknowledgedHeartbeat != value) {
        link.acknowledgedHeartbeat = 0;
        link.lastAckTick           = -1;
    }
}

bool observeAck(PlayerLink& link, int heartbeat, int bpAck, int nowTick) noexcept {
    if (heartbeat <= 0 || nowTick < 0 || link.sentHeartbeat != heartbeat || bpAck != heartbeat) {
        return false;
    }
    link.acknowledgedHeartbeat = bpAck;
    link.lastAckTick           = nowTick;
    return true;
}

bool readyForRequest(PlayerLink const& link, int nowTick) noexcept {
    return link.sentHeartbeat > 0 && link.acknowledgedHeartbeat == link.sentHeartbeat
        && link.lastAckTick >= 0 && nowTick >= link.lastAckTick
        && nowTick - link.lastAckTick <= kHeartbeatTimeoutTicks;
}

} // namespace mfb::lock
