#include "core/remote/Transfer.h"

#include <numeric>

namespace bei::core::remote {
namespace {
void take(Stack& src, Stack& dst, int amount) {
    dst        = {src.kind, dst.count + amount};
    src.count -= amount;
    if (!src.count) src = {};
}

Plan attempt(Snapshot const& s, int sets) {
    int const        cells = static_cast<int>(s.needs.size());
    auto             left  = s.slots;
    auto             out   = left;
    std::vector<int> available(s.kinds.size());
    for (int i = 0; i < s.inventory + cells; ++i) {
        if (i >= s.inventory) out[i] = {};
        auto k = left[i].kind;
        if (k >= 0 && !s.kinds[k].locked) available[k] += left[i].count;
    }
    std::vector<int> order(cells);
    std::iota(order.begin(), order.end(), 0);
    std::vector<std::vector<int>> options(cells);
    for (int i = 0; i < cells; ++i) {
        int need = sets * s.needs[i];
        if (!need) continue;
        for (int k = 0; k < static_cast<int>(available.size()); ++k)
            if (available[k] >= need && s.kinds[k].limit >= need && (s.kinds[k].accepts & (1u << i)))
                options[i].push_back(k);
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return options[a].size() < options[b].size(); });
    for (int cell : order) {
        int need = sets * s.needs[cell];
        if (!need) continue;
        int best = -1;
        for (int k : options[cell])
            if (available[k] >= need && (best < 0 || available[k] > available[best])) best = k;
        if (best < 0) return {Status::Missing};
        available[best] -= need;
        // Use inputs already in the station before withdrawing from the inventory.
        for (int i = s.inventory + cells - 1; i >= 0 && need; --i) {
            if (left[i].kind != best) continue;
            int n = std::min(need, left[i].count);
            take(left[i], out[s.inventory + cell], n);
            need -= n;
        }
    }
    std::copy_n(left.begin(), s.inventory, out.begin());
    if (s.furnace && !out.back().count) {
        int best = -1;
        for (int i = 0; i < s.inventory; ++i) {
            int k = out[i].kind;
            if (k < 0 || s.kinds[k].locked || !s.kinds[k].fuel || s.kinds[k].accepts) continue;
            if (best < 0 || s.kinds[k].fuel > s.kinds[out[best].kind].fuel) best = i;
        }
        if (best >= 0) take(out[best], out.back(), out[best].count);
    }
    // Return leftovers only after reserving all inputs: a full inventory can still swap.
    for (int i = s.inventory; i < s.inventory + cells; ++i) {
        auto& src = left[i];
        for (int pass = 0; pass < 2; ++pass) {
            for (int j = 0; j < s.inventory && src.count; ++j) {
                auto& dst = out[j];
                if (dst.kind != (pass ? -1 : src.kind)) continue;
                int n = std::min(src.count, s.kinds[src.kind].limit - dst.count);
                if (n) take(src, dst, n);
            }
        }
        if (src.count) return {Status::Full};
    }
    return {Status::Done, std::move(out), sets};
}
} // namespace

Plan planTransfer(Snapshot const& s, bool maximum) {
    if (s.inventory < 1 || s.inventory > 36 || s.needs.empty() || s.needs.size() > 9
        || s.slots.size() != s.inventory + s.needs.size() + s.furnace || (s.furnace && s.needs.size() != 1)
        || std::none_of(s.needs.begin(), s.needs.end(), [](int n) { return n > 0; }))
        return {Status::Invalid};
    for (int n : s.needs)
        if (n < 0 || n > 64) return {Status::Invalid};
    for (int i = 0; i < static_cast<int>(s.slots.size()); ++i) {
        auto [k, n] = s.slots[i];
        if (k == -1 && !n) continue;
        if (k < 0 || k >= static_cast<int>(s.kinds.size()) || n < 1 || n > s.kinds[k].limit) return {Status::Invalid};
        if (i >= s.inventory && s.kinds[k].locked) return {Status::Denied};
    }
    Status failure = Status::Missing;
    for (int sets = maximum ? 64 : 1; sets > 0; --sets) {
        auto plan = attempt(s, sets);
        if (plan.status == Status::Done) return plan;
        if (plan.status == Status::Full) failure = Status::Full;
    }
    return {failure};
}
} // namespace bei::core::remote
