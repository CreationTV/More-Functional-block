#ifndef LL_SHARED_IMPORT
// Bedrock headers contain inline bodies marked MCAPI; keep them local to this
// translation unit. LL entry points are still linked from the official SDK.
#define LL_SHARED_IMPORT
#endif

#include "mfb/lock_policy.hpp"

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/mod/RegisterHelper.h"

#include "ll/api/service/Bedrock.h"
#include "mc/network/packet/ItemStackResponseContainerInfo.h"
#include "mc/network/packet/ItemStackResponseInfo.h"
#include "mc/network/packet/ItemStackResponsePacket.h"
#include "mc/server/ServerLevel.h"
#include "mc/world/DataDrivenBlockContainer.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/containers/ContainerEnumName.h"
#include "mc/world/containers/FullContainerName.h"
#include "mc/world/inventory/network/ContainerScreenContext.h"
#include "mc/world/inventory/network/ItemStackNetManagerServer.h"
#include "mc/world/inventory/network/ItemStackNetResult.h"
#include "mc/world/inventory/network/ItemStackRequestAction.h"
#include "mc/world/inventory/network/ItemStackRequestActionConsume.h"
#include "mc/world/inventory/network/ItemStackRequestActionDestroy.h"
#include "mc/world/inventory/network/ItemStackRequestActionDrop.h"
#include "mc/world/inventory/network/ItemStackRequestActionPlace.h"
#include "mc/world/inventory/network/ItemStackRequestActionSwap.h"
#include "mc/world/inventory/network/ItemStackRequestActionTake.h"
#include "mc/world/inventory/network/ItemStackRequestActionTransferBase.h"
#include "mc/world/inventory/network/ItemStackRequestActionType.h"
#include "mc/world/inventory/network/ItemStackRequestBatch.h"
#include "mc/world/inventory/network/ItemStackRequestData.h"
#include "mc/world/inventory/network/ItemStackRequestSlotInfo.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/actor/BlockActor.h"
#include "mc/world/level/block/actor/component/ContainerBlockActorComponent.h"
#include "mc/world/scores/Objective.h"
#include "mc/world/scores/PlayerScoreSetFunction.h"
#include "mc/world/scores/ScoreInfo.h"
#include "mc/world/scores/Scoreboard.h"
#include "mc/world/scores/ScoreboardOperationResult.h"

#include <atomic>
#include <chrono>
#include <climits>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class Entry {
public:
    static Entry&                             getInstance();
    static std::shared_ptr<ll::mod::NativeMod> getSelf();
    bool load();
    bool unload();
};

namespace {

using namespace mfb::lock;

// LL only reads this state and writes its own scoreboard counters. The BP owns
// items, icons and persistent lock state; no item mutator is called here.
std::atomic<bool>                          gActive{false};
HeartbeatScheduler                         gScheduler{0};
int                                        gServerTicks{0};
std::unordered_map<Player const*, PlayerLink> gLinks;

std::uint64_t makeStartupEntropy() noexcept {
    std::uint64_t x = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()
    );
    x ^= static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&gScheduler));
    try {
        std::random_device rd;
        x ^= static_cast<std::uint64_t>(rd()) << 32;
        x ^= static_cast<std::uint64_t>(rd());
    } catch (...) {
        x ^= static_cast<std::uint64_t>(
            std::chrono::high_resolution_clock::now().time_since_epoch().count()
        );
    }
    return x;
}

struct DecodedSlot {
    bool    known{false};
    bool    isCursor{false};
    SlotRef ref{};
};

DecodedSlot decodeSlot(ItemStackRequestSlotInfo const& info) {
    DecodedSlot out{};
    ContainerEnumName name = info.mFullContainerName.mName;
    bool        isTarget{false};

    switch (name) {
    case ContainerEnumName::LevelEntityContainer:
    case ContainerEnumName::CrafterLevelEntityContainer:
    case ContainerEnumName::DynamicContainer:
        isTarget = true;
        break;
    case ContainerEnumName::CursorContainer:
        out.isCursor = true;
        [[fallthrough]];
    case ContainerEnumName::CombinedHotbarAndInventoryContainer:
    case ContainerEnumName::InventoryContainer:
    case ContainerEnumName::HotbarContainer:
    case ContainerEnumName::ArmorContainer:
    case ContainerEnumName::OffhandContainer:
        break;
    default:
        // Unknown families are never guessed into a harmless bucket.
        return out;
    }

    out.known = true;
    out.ref   = {isTarget ? SlotSpace::Target : SlotSpace::Other, info.mSlot};
    return out;
}

RequestKind mapKind(ItemStackRequestActionType type) {
    switch (type) {
    case ItemStackRequestActionType::Take: return RequestKind::Take;
    case ItemStackRequestActionType::Place: return RequestKind::Place;
    case ItemStackRequestActionType::Swap: return RequestKind::Swap;
    case ItemStackRequestActionType::Drop: return RequestKind::Drop;
    case ItemStackRequestActionType::Destroy: return RequestKind::Destroy;
    case ItemStackRequestActionType::Consume: return RequestKind::Consume;
    default: return RequestKind::Other;
    }
}

RequestAction decodeAction(ItemStackRequestAction const& raw) {
    RequestAction out{};
    out.kind = mapKind(raw.mActionType);
    if (out.kind == RequestKind::Other) {
        return out;
    }

    // These six action types are represented by the same transfer base layout.
    auto const& transfer = static_cast<ItemStackRequestActionTransferBase const&>(raw);
    auto const  src      = decodeSlot(transfer.mSrc);
    auto const  dst      = decodeSlot(transfer.mDst);
    if (!src.known || !dst.known) {
        return out;
    }
    out.hasSlots    = true;
    out.src         = src.ref;
    out.dst         = dst.ref;
    out.dstIsCursor = dst.isCursor;
    out.amount      = transfer.mAmount;
    return out;
}

std::vector<Request> decodeBatch(ItemStackRequestBatch const& batch) {
    std::vector<Request> result;
    auto& rawRequests = batch.mRequests.get();
    result.reserve(rawRequests.size());
    for (auto const& requestPtr : rawRequests) {
        Request decoded{};
        if (requestPtr) {
            auto& rawActions = requestPtr->mActions.get();
            decoded.actions.reserve(rawActions.size());
            for (auto const& actionPtr : rawActions) {
                if (!actionPtr) {
                    RequestAction invalid{};
                    invalid.kind     = RequestKind::Other;
                    invalid.hasSlots = false;
                    decoded.actions.push_back(invalid);
                } else {
                    decoded.actions.push_back(decodeAction(*actionPtr));
                }
            }
        } else {
            RequestAction invalid{};
            invalid.kind     = RequestKind::Other;
            invalid.hasSlots = false;
            decoded.actions.push_back(invalid);
        }
        result.push_back(std::move(decoded));
    }
    return result;
}

bool readSnapshot(BlockActor* actor, Model& model) {
    if (!actor) {
        return false;
    }
    auto* component = actor->mContainer.get();
    if (!component) {
        return false;
    }
    auto* container = component->mContainer.get();
    if (!container) {
        return false;
    }
    auto& items = container->mItems.get();
    if (items.size() != static_cast<std::size_t>(kSlotCount)) {
        return false;
    }

    model.slotCount = static_cast<std::uint8_t>(items.size());
    auto const& control = items[kControlSlot];
    model.marker = control.mCount == 1 ? markerFromItem(control.getTypeName(), 1) : MarkerState::Invalid;

    model.templateEntitiesPresent = false;
    for (std::size_t i = kTemplateFirst; i <= kTemplateLast; ++i) {
        // Any positive item count means a real template entity is present,
        // even if the icon or the handshake is stale or wrong.
        if (items[i].mCount > 0) {
            model.templateEntitiesPresent = true;
            break;
        }
    }
    return true;
}

Objective* ensureObjective(Scoreboard& scoreboard, std::string_view name) {
    std::string key(name);
    if (auto* existing = scoreboard.getObjective(key)) {
        return existing;
    }
    auto const* criteria = scoreboard.getCriteria("dummy");
    if (!criteria) {
        return nullptr;
    }
    return scoreboard.addObjective(key, key, *criteria);
}

int scoreOf(Objective const& objective, ScoreboardId const& id) {
    auto const info = objective.getPlayerScore(id);
    return info.mValid ? info.mValue : 0;
}

void setScore(
    Scoreboard&     scoreboard,
    Objective&      objective,
    ScoreboardId const& id,
    int             value
) {
    ScoreboardOperationResult result{};
    scoreboard.modifyPlayerScore(result, id, objective, value, PlayerScoreSetFunction::Set);
}

// Refreshes a player's LL-side view of the handshake. Read-only with respect to
// items and BP-written scores except for the scoreboard's own player id table.
bool refreshLink(Scoreboard& scoreboard, Player& player, PlayerLink& link) {
    auto* hb = scoreboard.getObjective(std::string(kHeartbeatObjective));
    auto* bp = scoreboard.getObjective(std::string(kAckObjective));
    if (!hb || !bp) {
        return false;
    }
    auto const& id = scoreboard.createScoreboardId(player);
    int hbValue = scoreOf(*hb, id);
    int bpValue = scoreOf(*bp, id);
    observeAck(link, hbValue, bpValue, gServerTicks);
    return readyForRequest(link, gServerTicks);
}

void pruneLinks(std::unordered_set<Player const*> const& online) {
    for (auto it = gLinks.begin(); it != gLinks.end();) {
        if (!online.contains(it->first)) {
            it = gLinks.erase(it);
        } else {
            ++it;
        }
    }
}

void afterServerTick(ServerLevel& level) noexcept {
    if (!gActive.load(std::memory_order_acquire)) {
        return;
    }
    try {
        auto& scoreboard = level.getScoreboard();

        // Never emit a heartbeat until all three protocol objectives are ready.
        auto* hb = ensureObjective(scoreboard, kHeartbeatObjective);
        auto* bp = ensureObjective(scoreboard, kAckObjective);
        auto* rq = ensureObjective(scoreboard, kRequestObjective);
        if (!hb || !bp || !rq) {
            return;
        }

        if (gServerTicks == 0) Entry::getSelf()->getLogger().info("crafter tick active, scoreboard ready");
        if (gServerTicks < INT_MAX) {
            ++gServerTicks;
        }
        std::optional<int> emitted = gScheduler.onTick();

        std::unordered_set<Player const*> online;
        level.forEachPlayer([&](Player& player) -> bool {
            online.insert(&player);
            auto const& id   = scoreboard.createScoreboardId(player);
            PlayerLink& link = gLinks[&player];
            if (emitted) {
                // The only LL-written liveness signal. BP echoes this exact
                // value into mfbctl_bp when its guards are active.
                setScore(scoreboard, *hb, id, *emitted);
                onHeartbeatSent(link, *emitted, gServerTicks);
            }
            (void)refreshLink(scoreboard, player, link);
            return true;
        });
        pruneLinks(online);
    } catch (...) {
        // A transient failure only withholds heartbeat refresh; BP times out.
        // The request hook still fails closed for a crafter screen.
        try {
            static bool warned = false;
            if (!warned) Entry::getSelf()->getLogger().error("heartbeat failed, withholding native access");
            warned = true;
        } catch (...) {
        }
    }
}

// Use SDK 26.51.9 symbol names for both hooks. The MSVC delay-load stubs in
// our DLL are not the actual server functions. The tick work is
// noexcept, and origin() is called exactly once for every original tick.
LL_TYPE_INSTANCE_HOOK(
    ServerLevelSubTickHook,
    ll::memory::HookPriority::Normal,
    ServerLevel,
    ll::memory::SymbolView{"?$_subTick@ServerLevel@@QEAAXXZ"},
    void
)
{
    afterServerTick(*this);
    origin();
}

void rejectBatchNoThrow(Player& player, ItemStackRequestBatch const& batch) noexcept {
    try {
        ItemStackResponsePacket packet{};
        auto&                      responses = packet.mResponses.get();

        for (auto const& requestPtr : batch.mRequests.get()) {
            if (!requestPtr) {
                continue;
            }
            ItemStackResponseInfo info{};
            info.mResult = ItemStackNetResult::Error;
            info.mClientRequestId.get() = requestPtr->mClientRequestId.get();
            responses.push_back(std::move(info));
        }
        if (!responses.empty()) {
            // Only the requesting player receives the rejection. No container
            // contents are invented, rewritten, or sent to anyone else.
            packet.sendTo(player);
        }
    } catch (...) {
        // No fallthrough to vanilla: the packet remains rejected server-side.
    }
}

// Evaluates the whole packet against one snapshot before any of its actions can
// run. Only the caller may call origin, and only for Decision::Allow.
Decision inspectCurrentBatch(
    ItemStackNetManagerServer& manager,
    ItemStackRequestBatch const& batch
) {
    auto const& context = manager.getScreenContext();
    auto*       actor   = context.tryGetBlockActor();
    if (!actor) {
        return Decision::Allow;
    }

    Player&     player = manager.mPlayer;
    auto&       region = player.getDimensionBlockSource();
    auto const& block  = region.getBlock(actor->getPosition());
    if (block.getTypeName() != kCrafterTypeId) {
        return Decision::Allow;
    }

    Model model{};
    if (!readSnapshot(actor, model)) {
        return Decision::Reject;
    }

    auto&       scoreboard = player.getLevel().getScoreboard();
    PlayerLink& link       = gLinks[&player];
    model.handshakeReady   = refreshLink(scoreboard, player, link);

    std::vector<Request> requests = decodeBatch(batch);
    return evaluateBatch(model, std::span<Request const>(requests));
}

bool signalToggle(Player& player) {
    auto&       scoreboard = player.getLevel().getScoreboard();
    auto*       requests   = scoreboard.getObjective(std::string(kRequestObjective));
    PlayerLink& link       = gLinks[&player];
    if (!requests || !refreshLink(scoreboard, player, link) || !readyForRequest(link, gServerTicks)) {
        return false;
    }

    auto const& id      = scoreboard.createScoreboardId(player);
    int const   current = scoreOf(*requests, id);
    int const   next    = nextRequestValue(current);
    setScore(scoreboard, *requests, id, next);
    return true;
}

LL_TYPE_INSTANCE_HOOK(
    RequestBatchHook,
    ll::memory::HookPriority::Highest,
    ItemStackNetManagerServer,
    ll::memory::SymbolView{"?handleRequestBatch@ItemStackNetManagerServer@@QEAAXAEBVItemStackRequestBatch@@V?$NonOwnerPointer@VTextFilteringProcessor@@@Bedrock@@@Z"},
    void,
    ItemStackRequestBatch const&                       requestBatch,
    Bedrock::NonOwnerPointer<TextFilteringProcessor>   textFilteringProcessor
)
{
    if (!gActive.load(std::memory_order_acquire)) {
        origin(requestBatch, textFilteringProcessor);
        return;
    }

    try {
        Decision decision = inspectCurrentBatch(*this, requestBatch);

        if (decision == Decision::Allow) {
            origin(requestBatch, textFilteringProcessor);
            return;
        }

        if (decision == Decision::Toggle) {
            try {
                (void)signalToggle(mPlayer);
            } catch (...) {
                // Toggle stays rejected; no item movement is allowed to leak
                // in because the request counter could not be advanced.
            }
        }

        rejectBatchNoThrow(mPlayer, requestBatch);
    } catch (...) {
        // If the target was a crafter screen, any inspection failure rejects
        // the whole packet without calling vanilla. For other screens, a
        // failure before target resolution also avoids guessing about state.
        rejectBatchNoThrow(mPlayer, requestBatch);
    }
}

} // namespace

Entry& Entry::getInstance() {
    static Entry instance;
    return instance;
}

std::shared_ptr<ll::mod::NativeMod> Entry::getSelf() {
    return ll::mod::NativeMod::current();
}

bool Entry::load() {
    try {
        gActive.store(false, std::memory_order_release);
        gLinks.clear();
        gServerTicks = 0;

        if (RequestBatchHook::hook() != 0) {
            getSelf()->getLogger().error("could not install native request batch guard");
            return false;
        }
        if (ServerLevelSubTickHook::hook() != 0) {
            RequestBatchHook::unhook();
            getSelf()->getLogger().error("could not install server-level tick hook");
            return false;
        }

        gScheduler = HeartbeatScheduler(makeStartupEntropy());
        gScheduler.arm();
        gActive.store(true, std::memory_order_release);
        getSelf()->getLogger().info("native request guard armed; waiting for BP handshake");
        return true;
    } catch (...) {
        gScheduler.disarm();
        gActive.store(false, std::memory_order_release);
        getSelf()->getLogger().error("failed to arm native request guard");
        return false;
    }
}

bool Entry::unload() {
    if (!gActive.load(std::memory_order_acquire)) {
        return true;
    }

    // Refuse hot unload while any player is online. With a player present a
    // screen may still be open, and removing the hooks would reopen native
    // access to template/locked slots. Unload during shutdown has no players.
    auto lastLevel = ll::service::getLevel();
    if (lastLevel) {
        bool online = false;
        try {
            lastLevel->forEachPlayer([&](Player&) -> bool {
                online = true;
                return false;
            });
        } catch (...) {
            getSelf()->getLogger().error("cannot verify online players; refusing hot unload");
            return false;
        }
        if (online) {
            getSelf()->getLogger().error("players online; refusing hot unload of native request guard");
            return false;
        }
    }

    gScheduler.disarm();
    gActive.store(false, std::memory_order_release);
    bool batchOk = RequestBatchHook::unhook();
    bool tickOk  = ServerLevelSubTickHook::unhook();
    gLinks.clear();
    if (!batchOk || !tickOk) {
        getSelf()->getLogger().error("one or more native hooks did not report a clean unhook");
        return false;
    }
    getSelf()->getLogger().info("native request guard unloaded");
    return true;
}

LL_REGISTER_MOD(Entry, Entry::getInstance());




