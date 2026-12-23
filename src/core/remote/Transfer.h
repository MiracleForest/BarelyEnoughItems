#pragma once

#include "core/remote/Protocol.h"

#include <vector>

namespace bei::core::remote {

// A kind is the index of a representative original stack. Only truly stackable items
// with identical data share a kind. Recipe membership is computed by the game on BDS.
struct Stack {
    int  kind = -1;
    int  count{};
    bool operator==(Stack const&) const = default;
};
struct Kind {
    int  limit{};
    Word accepts{}; // bit i = matches recipe cell i
    int  fuel{};    // 0 = not fuel, higher = preferred
    bool locked{};
};
struct Snapshot {
    std::vector<Kind>  kinds;
    std::vector<Stack> slots; // inventory, inputs in cell order, optional fuel
    int                inventory{};
    std::vector<int>   needs;
    bool               furnace{};
};
struct Plan {
    Status             status;
    std::vector<Stack> slots;
    int                sets{};
};
Plan planTransfer(Snapshot const& before, bool maximum);

// All writes run synchronously. The adapter pre-materializes every resulting stack;
// failed writes are detected by read-back and the touched slots restored in reverse.
template <class Matches, class Write>
bool commit(Snapshot const& before, Plan const& plan, Matches matches, Write write) {
    if (plan.status != Status::Done || plan.slots.size() != before.slots.size()) return false;
    std::vector<int> changed;
    for (int i = 0; i < static_cast<int>(plan.slots.size()); ++i) {
        if (!matches(i, false)) return false;
        if (before.slots[i] != plan.slots[i]) changed.push_back(i);
    }
    std::size_t attempted = 0;
    try {
        for (int i : changed) {
            if (!matches(i, false)) break;
            ++attempted;
            write(i, true);
            if (!matches(i, true)) break;
        }
        if (attempted == changed.size()
            && std::all_of(changed.begin(), changed.end(), [&](int i) { return matches(i, true); }))
            return true;
    } catch (...) {
        // A container listener can throw after changing its slot. Restore it too.
    }
    while (attempted) {
        int i = changed[--attempted];
        try {
            write(i, false);
        } catch (...) {
            // Continue restoring the other slots; the adapter resyncs on failure.
        }
    }
    return false;
}
} // namespace bei::core::remote
