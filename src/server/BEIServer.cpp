#include "game/ActionPackets.h"

#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerDisconnectEvent.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/Bedrock.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/network/NetEventCallback.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/server/ServerPlayer.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/PlayerCommandOrigin.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/item/Item.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/registry/ItemRegistryRef.h"
#include "mc/world/level/Level.h"

#include <chrono>
#include <format>
#include <unordered_map>

namespace bei::server {
using namespace core::remote;
Status transfer(ServerPlayer&, Message const&);

namespace {
using Clock = std::chrono::steady_clock;
struct Connection {
    Ledger            ledger;
    Clock::time_point next;
};
std::unordered_map<std::int64_t, Connection> connections;
bool                                         enabled{};

Status give(ServerPlayer& player, Message const& m) {
    auto& level = player.getLevel();
    auto  item  = level.getItemRegistry().lookupByNameNoAlias(std::string_view(m.id));
    if (!item.get()) return Status::Invalid;
    ItemStack stack;
    stack.reinit(*item.get(), 1, int(m.aux));
    if (stack.isNull()) return Status::Invalid;
    auto&      inventory = player.getInventory();
    Word const limit     = stack.getMaxStackSize();
    Word       space     = 0;
    for (int i = 0; i < inventory.getContainerSize() && space < m.value; ++i) {
        if (inventory.isSlotDisabled(i)) continue;
        auto const& dst = inventory.getItem(i);
        if (dst.isNull()) space += limit;
        else if (dst.mCount < limit && dst.isStackable(stack) && dst.hasSameUserData(stack))
            space += limit - dst.mCount;
    }
    auto decision = checkGive(
        level.hasCommandsEnabled(),
        player.getCommandPermissionLevel() >= CommandPermissionLevel::GameDirectors,
        m.value,
        limit,
        space
    );
    if (decision != Status::Ready) return decision;
    stack.set(int(m.value));
    if (!inventory.canAdd(stack)) return Status::Full;
    // Only a validated identifier and decimal numbers reach the parser. Keep the
    // player's actual permissions and the vanilla command's item handling.
    PlayerCommandOrigin origin(level, player.getOrCreateUniqueID());
    auto                command = std::format("give @s {} {} {}", m.id, m.value, m.aux);
    auto                output  = ll::command::CommandRegistrar::getServerInstance().executeCommand(command, origin);
    return output.mSuccessCount ? Status::Done : Status::Denied;
}
} // namespace

class ActionHandler final : public ll::network::PacketHandlerBase<ActionHandler, game::Request> {
public:
    void handlePacket(
        NetworkIdentifier const& source,
        NetEventCallback&        callback,
        ll::network::PacketSide  side,
        game::Request const&     packet
    ) const {
        if (!enabled || side != ll::network::PacketSide::Server) return;
        auto handler = ll::service::getServerNetworkHandler();
        if (!handler || static_cast<NetEventCallback*>(handler.as_ptr()) != &callback) return;
        auto* player = handler->$_getServerPlayer(source, packet.mSenderSubId);
        if (!player || !game::Reply::canSendTo(*player)) return;
        auto const& m          = packet.message;
        auto&       connection = connections[player->getOrCreateUniqueID().rawID];
        auto&       ledger     = connection.ledger;
        game::Reply reply;
        if (!m.sequence) {
            if (!ledger.hello(m)) return;
            reply.message = {m.session, 0, Word(Status::Ready), VERSION, ledger.capabilities};
        } else {
            if (!ledger.accept(m)) return;
            Status result = Status::Busy;
            auto   now    = Clock::now();
            if (now >= connection.next) {
                connection.next = now + std::chrono::milliseconds(100);
                if (!player->isAlive() || player->isSpectator()) result = Status::Denied;
                else result = m.code == Word(Op::Give) ? give(*player, m) : transfer(*player, m);
            }
            reply.message = {m.session, m.sequence, Word(result)};
        }
        reply.sendTo(*player);
    }
};

class BEIServer {
public:
    static BEIServer& getInstance() {
        static BEIServer instance;
        return instance;
    }
    ll::mod::NativeMod& getSelf() const { return self; }
    bool                load() { return true; }
    bool                enable() {
        auto& bus = ll::event::EventBus::getInstance();
        listeners.push_back(bus.emplaceListener<ll::event::PlayerDisconnectEvent>([](auto& e) {
            connections.erase(e.self().getOrCreateUniqueID().rawID);
        }));
        listeners.push_back(bus.emplaceListener<ll::event::ServerStoppingEvent>([](auto&) { connections.clear(); }));
        enabled = true;
        return true;
    }
    bool disable() {
        enabled = false;
        for (auto& listener : listeners) ll::event::EventBus::getInstance().removeListener(listener);
        listeners.clear();
        connections.clear();
        return true;
    }

private:
    ll::mod::NativeMod&                 self = *ll::mod::NativeMod::current();
    std::vector<ll::event::ListenerPtr> listeners;
};
} // namespace bei::server

LL_REGISTER_MOD(bei::server::BEIServer, bei::server::BEIServer::getInstance());
