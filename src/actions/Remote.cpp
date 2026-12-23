#include "actions/Remote.h"

#if BEI_LL_VERSION >= 2660
#include "actions/TransferPlanner.h"
#include "app/I18n.h"
#include "game/ActionPackets.h"
#include "game/Game.h"
#include "mod/Log.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/service/Bedrock.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/world/containers/managers/models/ContainerManagerModel.h"

#include <charconv>
#include <chrono>

namespace bei::actions::remote {
using namespace core::remote;
namespace {
using Clock = std::chrono::steady_clock;
ClientSession                       state;
Word                                generation{};
Clock::time_point                   deadline;
std::vector<ll::event::ListenerPtr> listeners;

void feedback(Status result) {
    auto* player = game::currentPlayer();
    if (!player) return;
    std::string text;
    switch (result) {
    case Status::Done:
        text = app::tr("bei.remote.done", "Done");
        break;
    case Status::Missing:
        text = app::tr("bei.actions.transfer.missing", "Missing items");
        break;
    case Status::Full:
        text = app::tr("bei.remote.full", "Not enough inventory space");
        break;
    case Status::Denied:
        text = app::tr("bei.remote.denied", "The server refused this action");
        break;
    case Status::Stale:
        text = app::tr("bei.remote.stale", "Check the open container and cursor");
        break;
    case Status::Busy:
        text = app::tr("bei.remote.busy", "Another action is in progress");
        break;
    default:
        text = app::tr("bei.remote.invalid", "The server could not apply this action");
        break;
    }
    player->displayClientMessage("[BEI] " + text, std::nullopt);
}

bool available() {
    return state.session && game::currentPlayer() && !ll::service::getLevel() && game::Request::canSendToServer();
}

void tick() {
    if (!state.session || Clock::now() < deadline) return;
    if (state.pending) {
        state.pending = 0;
        if (auto* player = game::currentPlayer())
            player->displayClientMessage(
                app::tr("bei.remote.timeout", "BEI: No reply. Check your inventory."),
                std::nullopt
            );
    }
    if (state.capabilities || !available()) return;
    deadline = Clock::now() + std::chrono::seconds(3);
    game::Request request;
    request.message = {state.session, 0, Word(Op::Hello), VERSION, All};
    request.sendToServer();
}

std::optional<bool> submit(Message m) {
    if (state.pending) {
        feedback(Status::Busy);
        return false;
    }
    if (!available() || !(state.capabilities & capability(static_cast<Op>(m.code)))) return {};
    if (!state.begin(m)) return false;
    deadline = Clock::now() + std::chrono::seconds(8);
    game::Request request;
    request.message = std::move(m);
    request.sendToServer();
    return true;
}
} // namespace

class ReplyHandler final : public ll::network::PacketHandlerBase<ReplyHandler, game::Reply> {
public:
    void handlePacket(
        NetworkIdentifier const&,
        NetEventCallback&,
        ll::network::PacketSide side,
        game::Reply const&      reply
    ) const {
        auto const& m = reply.message;
        if (side != ll::network::PacketSide::Client || !state.receive(m)) return;
        if (!m.sequence) log().info("BEI companion: protocol {}, capabilities {}", VERSION, state.capabilities);
        else {
            log().info("BEI companion: request {} result {}", m.sequence, m.code);
            feedback(static_cast<Status>(m.code));
        }
    }
};

void install() {
    auto& bus = ll::event::EventBus::getInstance();
    listeners.push_back(bus.emplaceListener<ll::event::ClientJoinLevelEvent>([](auto&) {
        if (!++generation) ++generation;
        state    = {generation};
        deadline = {};
    }));
    listeners.push_back(bus.emplaceListener<ll::event::ClientExitLevelEvent>([](auto&) { state = {}; }));
    listeners.push_back(bus.emplaceListener<ll::event::ClientLevelTickEvent>([](auto&) { tick(); }));
}

void uninstall() {
    for (auto& l : listeners) ll::event::EventBus::getInstance().removeListener(l);
    listeners.clear();
    state = {};
}

std::optional<bool> transfer(ContainerManagerController& mgr, core::RecipeView const& recipe, bool maximum, int grid) {
    if (state.pending) return false;
    if (!available() || !state.capabilities || recipe.id.empty() || recipe.id.size() > 256) return {};
    Op op;
    switch (stationFor(recipe.category)) {
    case Station::Crafting:
        op = grid == 2 ? Op::Inventory : Op::Table;
        break;
    case Station::Furnace:
        op = Op::Furnace;
        break;
    case Station::BlastFurnace:
        op = Op::Blast;
        break;
    case Station::Smoker:
        op = Op::Smoker;
        break;
    case Station::SmithingTable:
        op = Op::Smithing;
        break;
    default:
        return {};
    }
    // Synthetic crafting examples have no corresponding registered recipe.
    if (recipe.netId.empty() && recipe.id.starts_with("bei:special/")) return {};
    Word net{};
    if (!recipe.netId.empty()) {
        auto end    = recipe.netId.data() + recipe.netId.size();
        auto result = std::from_chars(recipe.netId.data(), end, net);
        if (result.ec != std::errc{} || result.ptr != end) return {};
    }
    auto model = mgr.mContainerManagerModel.lock();
    if (!model) return false;
    return submit({0, 0, Word(op), net, Word(maximum), Word(model->getContainerId()), recipe.id});
}

std::optional<bool> give(core::ItemKey const& item, int count, int aux) {
    return submit({0, 0, Word(Op::Give), Word(count), Word(aux), 0, item.id});
}
} // namespace bei::actions::remote
#else
namespace bei::actions::remote {
void                install() {}
void                uninstall() {}
std::optional<bool> transfer(ContainerManagerController&, core::RecipeView const&, bool, int) { return {}; }
std::optional<bool> give(core::ItemKey const&, int, int) { return {}; }
} // namespace bei::actions::remote
#endif
