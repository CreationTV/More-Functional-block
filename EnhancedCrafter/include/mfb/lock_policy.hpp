#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace mfb::lock {

// v150 protocol. The BP is the only writer of items and lock state. The LL
// adapter may only read snapshots and write the mfbctl_* scoreboard counters.
inline constexpr std::string_view kCrafterTypeId       = "mineblyat:enhanced_crafter";
inline constexpr std::string_view kLockRequestItem     = "mineblyat:ec_lock";
inline constexpr std::string_view kUnlockRequestItem   = "mineblyat:ec_unlock";
inline constexpr std::string_view kHeartbeatObjective  = "mfbctl_hb";
inline constexpr std::string_view kAckObjective        = "mfbctl_bp";
inline constexpr std::string_view kRequestObjective    = "mfbctl_req";

inline constexpr std::uint8_t kProductionSlots = 9;
inline constexpr std::uint8_t kTemplateFirst   = 9;
inline constexpr std::uint8_t kTemplateLast    = 17;
inline constexpr std::uint8_t kControlSlot     = 18;
inline constexpr std::uint8_t kSlotCount       = 19;
inline constexpr int          kHeartbeatPeriodTicks = 20;
inline constexpr int          kHeartbeatTimeoutTicks = 45;
inline constexpr int          kHeartbeatMaximum = 2'000'000'000;

// MarkerState describes the lock state represented by the icon currently in
// slot 18. ec_lock means "unlocked, click to lock"; ec_unlock means "locked,
// click to unlock". Name/lore are presentation owned by the BP and are not
// authorization inputs.
enum class MarkerState : std::uint8_t { Invalid, Unlocked, Locked };
enum class SlotSpace : std::uint8_t { Target, Other };
enum class RequestKind : std::uint8_t {
    Take,
    Place,
    Swap,
    Drop,
    Destroy,
    Consume,
    Other,
};
// Toggle always means: reject the entire packet without calling the vanilla
// handler, then increment mfbctl_req only if the handshake is still live.
enum class Decision : std::uint8_t { Allow, Reject, Toggle };

struct SlotRef {
    SlotSpace   container{SlotSpace::Other};
    std::uint8_t slot{0};
};

struct RequestAction {
    RequestKind  kind{RequestKind::Other};
    bool         hasSlots{false};
    SlotRef      src{};
    SlotRef      dst{};
    bool         dstIsCursor{false};
    std::uint16_t amount{0};
};

struct Request {
    std::vector<RequestAction> actions;
};

struct Model {
    MarkerState   marker{MarkerState::Invalid};
    std::uint8_t  slotCount{0};
    // True if any of slots 9..17 currently contains an item. This physical
    // condition takes priority over every icon and over handshake state.
    bool          templateEntitiesPresent{false};
    // True only while the per-player heartbeat/ack handshake is freshly ready.
    bool          handshakeReady{false};
};

MarkerState markerFromItem(std::string_view typeName, std::uint16_t amount);

// Validates a complete received packet before any of its actions is applied.
// While a crafter screen is open, malformed packets fail closed as a whole.
// Allow is the only result that may call the vanilla request handler.
Decision evaluateBatch(Model const& model, std::span<Request const> batch);

// Increment rule for mfbctl_req (kept in signed 32-bit positive range).
int nextRequestValue(int current);

// Startup-distinct, nonzero, positive heartbeat sequence. The sequence is
// seeded by the caller from process/time/random entropy at each load.
class HeartbeatSequence {
public:
    explicit HeartbeatSequence(std::uint64_t startupEntropy) noexcept;
    [[nodiscard]] int current() const noexcept;
    [[nodiscard]] int advance() noexcept;

private:
    int mCurrent{1};
};

// Armed only after all native hooks/resolvers are ready. Unarmed or disarmed
// schedulers emit no heartbeat at all, so the BP falls back after its timeout.
class HeartbeatScheduler {
public:
    explicit HeartbeatScheduler(std::uint64_t startupEntropy) noexcept;
    void arm() noexcept;
    void disarm() noexcept;
    [[nodiscard]] bool armed() const noexcept;
    [[nodiscard]] std::optional<int> onTick() noexcept;
    [[nodiscard]] int lastEmitted() const noexcept;

private:
    HeartbeatSequence mSequence;
    int mCountdown{0};
    int mLastEmitted{0};
    bool mArmed{false};
};

// Per-player LL-side view of the scoreboard handshake. An ack is meaningful
// only if it equals the exact heartbeat most recently sent to that player.
struct PlayerLink {
    int sentHeartbeat{0};
    int acknowledgedHeartbeat{0};
    int lastAckTick{-1};
};

void onHeartbeatSent(PlayerLink& link, int value, int nowTick) noexcept;
bool observeAck(PlayerLink& link, int heartbeat, int bpAck, int nowTick) noexcept;
bool readyForRequest(PlayerLink const& link, int nowTick) noexcept;

} // namespace mfb::lock
