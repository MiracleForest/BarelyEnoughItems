#include "core/remote/Transfer.h"

#include <gtest/gtest.h>

using namespace bei::core::remote;

TEST(RemoteProtocol, GiveRequiresBothPermissionAndRoomForTheWholeStack) {
    EXPECT_EQ(checkGive(false, true, 1, 64, 64), Status::Denied);
    EXPECT_EQ(checkGive(true, false, 1, 64, 64), Status::Denied);
    EXPECT_EQ(checkGive(true, true, 2, 1, 64), Status::Invalid);
    EXPECT_EQ(checkGive(true, true, 0, 64, 64), Status::Invalid);
    EXPECT_EQ(checkGive(true, true, 64, 64, 63), Status::Full);
    EXPECT_EQ(checkGive(true, true, 64, 64, 64), Status::Ready);
}

TEST(RemoteProtocol, BoundedWireAndGiveValidation) {
    Message m{17, 3, Word(Op::Give), 64, 2, 0, "minecraft:stone"};
    auto    decoded = Message::decode(m.encode());
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->encode(), m.encode());
    EXPECT_TRUE(decoded->validAction());
    EXPECT_FALSE(Message::decode(m.encode().substr(0, 23)));
    EXPECT_FALSE(Message::decode(std::string(Message::Limit + 1, 'x')));
    for (auto id : {"minecraft:stone 64", "bad\nid", "@a", "a:b:c", ":foo", "id:"}) {
        m.id = id;
        EXPECT_FALSE(m.validAction());
    }
    m.id    = "minecraft:stone";
    m.value = 0;
    EXPECT_FALSE(m.validAction());
    m.value = 256;
    EXPECT_FALSE(m.validAction());
}

TEST(RemoteProtocol, PerPlayerNegotiationAndReplay) {
    Ledger  a, b;
    Message hello{3, 0, 0, VERSION, Craft};
    Message m{3, 1, Word(Op::Table), 85, 0, 7, "recipe"};
    EXPECT_FALSE(a.accept(m));
    EXPECT_FALSE(a.hello({3, 0, 0, VERSION + 1, All}));
    ASSERT_TRUE(a.hello(hello));
    EXPECT_TRUE(a.accept(m));
    EXPECT_TRUE(a.hello(hello));
    EXPECT_FALSE(a.accept(m));
    EXPECT_FALSE(a.hello({4, 0, 0, VERSION, All}));
    EXPECT_FALSE(a.accept({3, 2, Word(Op::Give), 1, 0, 0, "minecraft:dirt"}));
    EXPECT_FALSE(a.accept({3, 2, Word(Op::Table), 1, 0, 101, "recipe"}));
    EXPECT_TRUE(b.hello(hello));
    EXPECT_TRUE(b.accept(m));
    a = {};
    EXPECT_FALSE(a.accept(m));
}

TEST(RemoteProtocol, ClientRequiresHandshakeAndMatchingReply) {
    ClientSession client{7};
    Message       m{0, 0, Word(Op::Table), 85, 1, 7, "recipe"};
    EXPECT_FALSE(client.begin(m));
    EXPECT_FALSE(client.receive({7, 0, Word(Status::Ready), VERSION + 1, All}));
    ASSERT_TRUE(client.receive({7, 0, Word(Status::Ready), VERSION, Craft}));
    EXPECT_TRUE(client.begin(m));
    EXPECT_FALSE(client.begin(m));
    EXPECT_FALSE(client.receive({8, 1, Word(Status::Done)}));
    EXPECT_FALSE(client.receive({7, 2, Word(Status::Done)}));
    EXPECT_TRUE(client.receive({7, 1, Word(Status::Denied)}));
    EXPECT_FALSE(client.receive({7, 1, Word(Status::Done)}));
    EXPECT_TRUE(client.begin(m));
    EXPECT_EQ(m.sequence, 2u);
    client = {};
    EXPECT_FALSE(client.receive({7, 2, Word(Status::Done)}));
}

TEST(RemoteTransfer, FullInventorySwapAndRejectionWithoutWrites) {
    Snapshot s{
        {{64, 1}, {64}},
        {{0, 1}, {1, 64}},
        1,
        {1}
    };
    auto plan = planTransfer(s, false);
    ASSERT_EQ(plan.status, Status::Done);
    EXPECT_EQ(
        plan.slots,
        (std::vector<Stack>{
            {1, 64},
            {0, 1 }
    })
    );
    s.slots[0].count = 2;
    EXPECT_EQ(planTransfer(s, false).status, Status::Full);
    s.kinds[0].locked = true;
    EXPECT_EQ(planTransfer(s, true).status, Status::Missing);
    s.kinds[1].locked = true;
    EXPECT_EQ(planTransfer(s, false).status, Status::Denied);
}

TEST(RemoteTransfer, SmithingAndDistinctMetadata) {
    Snapshot s{
        {{64, 1}, {1, 2}, {64, 4}},
        {{0, 2}, {1, 1}, {2, 3}, {}, {}, {}},
        3,
        {1, 1, 1}
    };
    auto p = planTransfer(s, true);
    ASSERT_EQ(p.status, Status::Done);
    EXPECT_EQ(p.sets, 1);
    EXPECT_EQ(
        p.slots,
        (std::vector<Stack>{
            {0, 1},
            {},
            {2, 2},
            {0, 1},
            {1, 1},
            {2, 1}
    })
    );
    Snapshot different{
        {{64, 1}, {64, 1}},
        {{0, 1}, {1, 1}, {}},
        2,
        {2}
    };
    EXPECT_EQ(planTransfer(different, false).status, Status::Missing);
}

TEST(RemoteTransfer, FuelNeverConsumesAnIngredientOrReplacesExistingFuel) {
    Snapshot s{
        {{64, 1, 2}, {64, 0, 1}},
        {{0, 12}, {1, 5}, {}, {}},
        2,
        {1},
        true
    };
    EXPECT_EQ(
        planTransfer(s, false).slots,
        (std::vector<Stack>{
            {0, 11},
            {},
            {0, 1},
            {1, 5}
    })
    );
    s.slots.back() = {1, 1};
    EXPECT_EQ(
        planTransfer(s, true).slots,
        (std::vector<Stack>{
            {},
            {1, 5},
            {0, 12},
            {1, 1}
    })
    );
}

TEST(RemoteTransfer, RejectStaleSnapshotAndRollbackAnyFailedWrite) {
    Snapshot s{
        {{64, 3}},
        {{0, 10}, {}, {}},
        1,
        {1, 1}
    };
    auto p = planTransfer(s, true);
    ASSERT_EQ(p.sets, 5);
    for (int refused : {-1, 0, 1, 2}) {
        auto live = s.slots;
        if (refused == -1) live[0].count--;
        auto original = live;
        int  writes   = 0;
        EXPECT_FALSE(commit(
            s,
            p,
            [&](int i, bool after) { return live[i] == (after ? p.slots[i] : s.slots[i]); },
            [&](int i, bool after) {
                ++writes;
                if (i != refused) live[i] = after ? p.slots[i] : s.slots[i];
            }
        ));
        EXPECT_EQ(live, original);
        if (refused == -1) EXPECT_EQ(writes, 0);
    }
}

TEST(RemoteTransfer, ConserveEachKindAcrossSmallInventories) {
    for (int a = 0; a <= 5; ++a)
        for (int b = 0; b <= 5; ++b)
            for (int c = 0; c <= 5; ++c) {
                Snapshot s{
                    {{5, 3}, {5, 2}},
                    {{a ? 0 : -1, a}, {b ? 1 : -1, b}, {c ? 1 : -1, c}, {}},
                    2,
                    {1, 1}
                };
                for (bool max : {false, true}) {
                    auto p = planTransfer(s, max);
                    if (p.status != Status::Done) {
                        EXPECT_TRUE(p.slots.empty());
                        continue;
                    }
                    int counts[2]{};
                    for (auto stack : p.slots) {
                        EXPECT_LE(stack.count, 5);
                        if (stack.count) counts[stack.kind] += stack.count;
                    }
                    EXPECT_EQ(counts[0], a);
                    EXPECT_EQ(counts[1], b + c);
                    EXPECT_EQ(p.slots[2].kind, 0);
                    EXPECT_EQ(p.slots[2].count, p.sets);
                    EXPECT_EQ(p.slots[3].count, p.sets);
                }
            }
}

TEST(RemoteTransfer, ThrowingListenerRestoresSourcesAndDestinations) {
    Snapshot s{
        {{64, 1}},
        {{0, 5}, {}},
        1,
        {1}
    };
    auto p     = planTransfer(s, false);
    auto live  = s.slots;
    auto apply = [&](bool fail) {
        return commit(
            s,
            p,
            [&](int i, bool after) { return live[i] == (after ? p.slots[i] : s.slots[i]); },
            [&](int i, bool after) {
                live[i] = after ? p.slots[i] : s.slots[i];
                if (fail && i == 1) throw 1;
            }
        );
    };
    EXPECT_FALSE(apply(true));
    EXPECT_EQ(live, s.slots);
    EXPECT_TRUE(apply(false));
    EXPECT_EQ(live, p.slots);
}
