#include "core/remote/Transfer.h"
#include "core/model/ItemKey.h"

#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/actor/player/PlayerUISlot.h"
#include "mc/world/containers/managers/models/ContainerManagerModel.h"
#include "mc/world/containers/models/ContainerModel.h"
#include "mc/world/item/Item.h"
#include "mc/world/item/ItemInstance.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/crafting/Recipe.h"
#include "mc/world/item/crafting/RecipeIngredient.h"
#include "mc/world/item/crafting/Recipes.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/actor/FurnaceBlockActor.h"

namespace bei::server {
using namespace core::remote;
namespace {
using Type = SharedTypes::Legacy::ContainerType;
using Name = ContainerEnumName;
struct Station {
    Type              type;
    std::string_view  tag;
    int               grid;
    std::vector<Name> slots;
};

std::optional<Station> station(Op op) {
    switch (op) {
    case Op::Inventory:
        return Station{Type::Inventory, "crafting_table", 2, {Name::CraftingInputContainer}};
    case Op::Table:
        return Station{Type::Workbench, "crafting_table", 3, {Name::CraftingInputContainer}};
    case Op::Furnace:
        return Station{
            Type::Furnace,
            "furnace",
            0,
            {Name::FurnaceIngredientContainer, Name::FurnaceFuelContainer}
        };
    case Op::Blast:
        return Station{
            Type::BlastFurnace,
            "blast_furnace",
            0,
            {Name::BlastFurnaceIngredientContainer, Name::FurnaceFuelContainer}
        };
    case Op::Smoker:
        return Station{
            Type::Smoker,
            "smoker",
            0,
            {Name::SmokerIngredientContainer, Name::FurnaceFuelContainer}
        };
    case Op::Smithing:
        return Station{
            Type::SmithingTable,
            "smithing_table",
            0,
            {Name::SmithingTableTemplateContainer,
              Name::SmithingTableInputContainer,
              Name::SmithingTableMaterialContainer}
        };
    default:
        return {};
    }
}

Recipe const* resolve(Recipes& recipes, Station const& s, Message const& m) {
    auto const& tags = recipes.mRecipes.get();
    auto        tag  = tags.find(HashedString{s.tag});
    if (tag == tags.end()) return nullptr;
    auto const& byId = tag->second;
    auto        it   = byId.find(m.id);
    if (it != byId.end() && it->second && (!m.value || Word(it->second->mRecipeNetId->mRawId) == m.value))
        return it->second.get();
    for (auto const& entry : byId)
        if (entry.second && entry.second->mRecipeId.get() == m.id
            && (!m.value || Word(entry.second->mRecipeNetId->mRawId) == m.value))
            return entry.second.get();
    return nullptr;
}

// Reconstruct the grid exclusively from the tagged recipe in this level, including
// empty cells and the repeated cells of shapeless recipes.
using Cells = std::vector<RecipeIngredient const*>;
Cells layout(Recipe const& recipe, Station const& s) {
    auto const& ingredients = recipe.mMyIngredients.get();
    if (ingredients.empty() || ingredients.size() > 9) return {};
    Cells cells;
    if (!s.grid) {
        if (ingredients.size() != (s.type == Type::SmithingTable ? 3u : 1u)) return {};
        for (auto& ing : ingredients) {
            if (!ing.mImpl.get() || ing.isNull()) return {};
            cells.push_back(&ing);
        }
    } else if (recipe.isShapeless()) {
        for (auto& ing : ingredients) {
            int n = std::max(1, int(ing.mStackSize));
            if (!ing.mImpl.get() || ing.isNull() || n > 9 || cells.size() + n > std::size_t(s.grid * s.grid)) return {};
            cells.insert(cells.end(), n, &ing);
        }
        cells.resize(s.grid * s.grid);
    } else {
        int w = recipe.mWidth, h = recipe.mHeight;
        if (w < 1 || h < 1 || w > s.grid || h > s.grid || ingredients.size() != std::size_t(w * h)) return {};
        cells.resize(s.grid * s.grid);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                auto& ing = recipe.getIngredient(x, y);
                if (ing.mImpl.get() && !ing.isNull()) cells[y * s.grid + x] = &ing;
            }
        }
    }
    return cells;
}

bool same(ItemStack const& a, ItemStack const& b) {
    if (a.isNull() || b.isNull()) return a.isNull() && b.isNull();
    return a.mCount == b.mCount && a.sameItemAndAuxAndBlockData(b) && a.hasSameUserData(b);
}

template <class Matches>
Snapshot
snapshot(std::vector<ItemStack> const& items, int size, std::vector<int> needs, bool furnace, Matches matches) {
    Snapshot before;
    before.inventory = size;
    before.furnace   = furnace;
    before.needs     = std::move(needs);
    before.kinds.resize(items.size());
    before.slots.resize(items.size());
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
        auto const& item = items[i];
        if (item.isNull()) continue;
        int k = i;
        for (int j = 0; j < i; ++j) {
            if (!items[j].isNull() && item.isStackable(items[j]) && item.hasSameUserData(items[j])
                && item.sameItemAndAuxAndBlockData(items[j])) {
                k = before.slots[j].kind;
                break;
            }
        }
        before.slots[i] = {k, item.mCount};
        if (k != i) continue;
        auto& kind  = before.kinds[k];
        kind.limit  = item.getMaxStackSize();
        kind.locked = item.mUserData && item.mUserData->contains("minecraft:item_lock");
        for (std::size_t n = 0; n < before.needs.size(); ++n)
            if (before.needs[n] && matches(n, item)) kind.accepts |= 1u << n;
        if (before.furnace && FurnaceBlockActor::isItemAllowedInFuelSlot(1, item, item.mCount)) {
            auto const id = item.getTypeName();
            kind.fuel     = id == "minecraft:coal" || id == "minecraft:charcoal" ? 2 : 1;
        }
    }
    return before;
}
} // namespace

Status transfer(ServerPlayer& player, Message const& m) {
    auto s       = station(static_cast<Op>(m.code));
    auto manager = player.mContainerManager;
    auto valid   = [&] {
        return s && manager && manager == player.mContainerManager && manager->getContainerType() == s->type
            && Word(manager->getContainerId()) == m.window && manager->isValid(5.0f)
            && player.mPlayerUIContainer->getItem(int(PlayerUISlot::CursorSelected)).isNull();
    };
    if (!valid()) return Status::Stale;
    auto&                        recipes = player.getLevel().getRecipes();
    auto*                        recipe  = resolve(recipes, *s, m);
    bool const                   furnace = capability(static_cast<Op>(m.code)) == Smelt;
    Cells                        cells;
    std::vector<int>             needs;
    std::optional<core::ItemKey> cacheKey;
    if (recipe) {
        cells = layout(*recipe, *s);
        if (cells.empty()) return Status::Invalid;
        bool single = furnace || (s->grid && recipe->isShapeless());
        for (auto* ing : cells) needs.push_back(!ing ? 0 : single ? 1 : std::max(1, int(ing->mStackSize)));
    } else {
        // SmeltingProvider also exposes cache-only recipes. The key is just a filter:
        // require an actual result for the precise station and real server stack below.
        if (!furnace || m.value) return Status::Invalid;
        auto prefix = "bei:" + std::string(s->tag) + "_cache/";
        if (!m.id.starts_with(prefix)) return Status::Invalid;
        cacheKey = core::ItemKey::parse(std::string_view(m.id).substr(prefix.size()));
        if (!cacheKey) return Status::Invalid;
        needs.push_back(1);
    }

    auto&     inventory = player.getInventory();
    int const size      = inventory.getContainerSize();
    if (size < 1 || size > 36) return Status::Stale;
    std::vector<std::pair<std::shared_ptr<ContainerModel>, int>> inputs;
    for (auto name : s->slots) {
        auto model = manager->_getContainer(name);
        int  n     = s->grid ? s->grid * s->grid : 1;
        if (!model || !model->isValid() || model->getContainerSize() != n) return Status::Stale;
        for (int i = 0; i < n; ++i) {
            if (model->isSlotDisabled(i)) return Status::Denied;
            inputs.emplace_back(model, i);
        }
    }
    auto read = [&](int i) -> ItemStack const& {
        if (i < size) return inventory.getItem(i);
        auto& [model, slot] = inputs[i - size];
        return model->getItemStack(slot);
    };
    std::vector<ItemStack> original;
    for (int i = 0; i < size + static_cast<int>(inputs.size()); ++i) original.emplace_back(read(i));
    auto before = snapshot(original, size, std::move(needs), furnace, [&](std::size_t n, ItemStack const& item) {
        if (recipe) return recipe->itemValidForRecipe(*cells[n], item, nullptr);
        return cacheKey->matches({item.getTypeName(), item.mAuxValue})
            && !recipes.getFurnaceRecipeResult(item, HashedString{s->tag}).isNull();
    });
    auto plan   = planTransfer(before, m.aux != 0);
    if (plan.status != Status::Done) return plan.status;

    // Copy the complete stack payload (including enchantments and damage), never the
    // representative's network identity: splitting a stack requires distinct IDs.
    std::vector<ItemStack> result(original.size());
    for (std::size_t i = 0; i < original.size(); ++i) {
        auto [k, n] = plan.slots[i];
        if (before.slots[i] == plan.slots[i]) continue;
        if (i < std::size_t(size) && inventory.isSlotDisabled(int(i))) return Status::Denied;
        if (!n) continue;
        auto& dst                        = result[i];
        static_cast<ItemStackBase&>(dst) = static_cast<ItemStackBase const&>(original[k]);
        dst.set(n);
        dst.serverInitNetId();
        if (dst.isNull() || dst.mCount != n) return Status::Invalid;
    }
    if (!valid()) return Status::Stale;
    bool ok = commit(
        before,
        plan,
        [&](int i, bool after) { return same(read(i), after ? result[i] : original[i]); },
        [&](int i, bool after) {
            auto const& item = after ? result[i] : original[i];
            if (i < size) inventory.setItem(i, item);
            else {
                auto& [model, slot] = inputs[i - size];
                model->setItem(slot, item);
            }
        }
    );
    player.sendInventory(false);
    manager->broadcastChanges();
    player.refreshContainer(*manager);
    return ok ? Status::Done : Status::Stale;
}
} // namespace bei::server
