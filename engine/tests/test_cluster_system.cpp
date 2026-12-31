// The cluster exchange with real files, sockets and clocks: the journal of a copy, the
// network between copies, and three copies with a client that follows the leader. The
// heavy test, real programs killed at random, is apps/le_cluster_lab.cpp.
#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

#include "le/cluster/cluster_client.hpp"
#include "le/cluster/cluster_exchange.hpp"
#include "le/net/free_ports.hpp"
#include "le/net/gap_requests.hpp"
#include "le/trading/trader.hpp"

namespace {
using namespace le;
using namespace le::cluster;

struct Folder {
    std::string path;
    Folder() {
        std::string name = (std::filesystem::temp_directory_path() / "le_cluster_XXXXXX").string();
        if (mkdtemp(name.data()) == nullptr) throw std::runtime_error("mkdtemp");
        path = name;
    }
    ~Folder() { std::filesystem::remove_all(path); }
};

raft::Entry entry(raft::Index i, raft::Term term = 1) {
    raft::Entry e;
    e.term = term;
    e.command.token = i;
    e.check = e.expected_check(i);
    return e;
}

// ---------------- the journal ----------------

struct ClusterFile : testing::Test {
    Folder folder;
    ClusterJournalConfig cfg;
    ClusterFile() {
        cfg.path = folder.path + "/j";
        cfg.capacity = 1000;
        cfg.create = true;
        cfg.boot = "first";
    }
    // Writes entries and then dies without closing the file: a copy of the file at this
    // moment is what the next start finds.
    void write_and_die(int entries, const std::function<void(ClusterJournal&)>& more = {}) {
        const std::string alive = cfg.path + ".alive";
        ClusterJournalConfig c = cfg;
        c.path = alive;
        {
            ClusterJournal j(c);
            j.save_vote(3, 1);
            for (int i = 1; i <= entries; ++i) ASSERT_TRUE(j.append(entry(static_cast<raft::Index>(i))));
            j.sync();
            if (more) more(j);
            std::filesystem::copy_file(alive, cfg.path);
        }
        cfg.create = false;
    }
    void damage(raft::Index i) {
        std::FILE* f = std::fopen(cfg.path.c_str(), "r+b");
        ASSERT_NE(f, nullptr);
        std::fseek(f, static_cast<long>(kClusterDataOffset + (i - 1) * sizeof(raft::Entry) + 8), SEEK_SET);
        std::fputc(0x5A, f);
        std::fclose(f);
    }
};

TEST_F(ClusterFile, AKilledProgramForgetsNothing) {
    write_and_die(10);
    const ClusterJournal j(cfg);
    EXPECT_EQ(j.last(), 10U);
    EXPECT_EQ(j.term(), 3U);
    EXPECT_EQ(j.voted_for(), 1);
    EXPECT_FALSE(j.recovering());
    EXPECT_EQ(j.at(10).command.token, 10U);
}

TEST_F(ClusterFile, AfterAPowerFailureOnlyWaitingForTheDiskCanBeTrusted) {
    for (const bool wait : {false, true}) {
        cfg.create = true;
        cfg.wait_for_disk = wait;
        cfg.boot = "first";
        write_and_die(10);
        cfg.boot = "second";
        {
            const ClusterJournal j(cfg);
            EXPECT_EQ(j.recovering(), !wait);
        }
        {
            // Closing properly does not bring back what was lost.
            const ClusterJournal j(cfg);
            EXPECT_EQ(j.recovering(), !wait);
        }
        {
            ClusterJournalConfig yes = cfg;
            yes.accept_loss = true;
            const ClusterJournal j(yes);
            EXPECT_FALSE(j.recovering());
        }
        std::filesystem::remove(cfg.path);
        std::filesystem::remove(cfg.path + ".alive");
    }
}

TEST_F(ClusterFile, WhatCountsIsHowTheFileWasWritten) {
    write_and_die(10);  // without waiting
    cfg.boot = "second";
    cfg.wait_for_disk = true;  // from now on, which does not help the past
    const ClusterJournal j(cfg);
    EXPECT_TRUE(j.recovering());
}

TEST_F(ClusterFile, AfterAProperEndANewStartOfTheMachineIsHarmless) {
    { ClusterJournal j(cfg); j.append(entry(1)); }
    cfg.create = false;
    cfg.boot = "second";
    const ClusterJournal j(cfg);
    EXPECT_FALSE(j.recovering());
    EXPECT_EQ(j.last(), 1U);
}

TEST_F(ClusterFile, RecoveredIsRemembered) {
    write_and_die(10);
    cfg.boot = "second";
    { ClusterJournal j(cfg); ASSERT_TRUE(j.recovering()); j.recovered(); EXPECT_FALSE(j.recovering()); }
    const ClusterJournal j(cfg);
    EXPECT_FALSE(j.recovering());
}

TEST_F(ClusterFile, ADamagedEntryEndsTheListAndIsNoticed) {
    write_and_die(10);
    damage(7);
    {
        const ClusterJournal j(cfg);
        EXPECT_EQ(j.last(), 6U);
        EXPECT_TRUE(j.recovering());
    }
    // Entries 8 to 10 were still good. They must not come back once 7 is filled in.
    ClusterJournal j(cfg);
    j.append(entry(7, 2));
    EXPECT_EQ(good_entries(&j.at(1), 1000), 7U);
}

TEST_F(ClusterFile, WhatWasCutOffStaysAway) {
    write_and_die(10, [](ClusterJournal& j) {
        j.cut(4);
        j.append(entry(5, 2));
    });
    const ClusterJournal j(cfg);
    EXPECT_EQ(j.last(), 5U);
    EXPECT_EQ(j.at(5).term, 2U);
    EXPECT_FALSE(j.recovering());
}

TEST_F(ClusterFile, AHalfWrittenVoteFallsBackToTheOneBefore) {
    write_and_die(0, [](ClusterJournal& j) { j.save_vote(4, 2); });
    {
        std::FILE* f = std::fopen(cfg.path.c_str(), "r+b");
        ASSERT_NE(f, nullptr);
        std::fseek(f, offsetof(ClusterJournalHeader, vote) + offsetof(ClusterJournalHeader::Vote, term), SEEK_SET);
        std::fputc(9, f);  // the second vote is in place 0
        std::fclose(f);
    }
    const ClusterJournal j(cfg);
    EXPECT_EQ(j.term(), 3U);
    EXPECT_EQ(j.voted_for(), 1);
}

TEST_F(ClusterFile, DurableMeansOnTheDiskOnlyWhenWeWait) {
    cfg.wait_for_disk = true;
    ClusterJournal j(cfg);
    j.append(entry(1));
    EXPECT_EQ(j.durable(), 0U);
    j.sync();
    EXPECT_EQ(j.durable(), 1U);
    ClusterJournalConfig fast = cfg;
    fast.path += "2";
    fast.wait_for_disk = false;
    ClusterJournal k(fast);
    k.append(entry(1));
    EXPECT_EQ(k.durable(), 1U);
}

TEST_F(ClusterFile, RefusesTheWrongFile) {
    { const ClusterJournal j(cfg); }
    EXPECT_THROW(ClusterJournal{cfg}, std::runtime_error);  // a "new" cluster with an old file
    cfg.create = false;
    { const ClusterJournal j(cfg); }
    const auto refused = [&](auto&& change) {
        ClusterJournalConfig c = cfg;
        change(c);
        EXPECT_THROW(ClusterJournal{c}, std::runtime_error);
    };
    refused([](auto& c) { c.node = 1; });
    refused([](auto& c) { c.cluster = 7; });
    refused([](auto& c) { c.capacity = 2000; });
    refused([](auto& c) { c.path += "_lost"; });
    const ClusterJournal j(cfg);
    refused([](auto&) {});  // in use
}

TEST_F(ClusterFile, FullIsFull) {
    cfg.capacity = 3;
    ClusterJournal j(cfg);
    for (raft::Index i = 1; i <= 3; ++i) EXPECT_TRUE(j.append(entry(i)));
    EXPECT_FALSE(j.append(entry(4)));
    EXPECT_EQ(j.last(), 3U);
}

// ---------------- the network between copies ----------------

raft::Message message(raft::NodeId from, raft::NodeId to, std::size_t count) {
    raft::Message m{};
    m.from = from;
    m.to = to;
    m.count = static_cast<decltype(m.count)>(count);
    return m;
}

TEST(ClusterNet, CarriesMessagesAndRefusesStrangers) {
    const auto where = net::free_ports(3, SOCK_DGRAM);
    PeerNet a(where, 0, {}), b(where, 1, {});
    const std::vector<raft::Entry> entries = {entry(1), entry(2)};
    a.send(message(0, 1, 2), entries.data(), 0);
    a.send(message(2, 1, 0), nullptr, 0);  // says it is from copy 2, but the address is that of 0
    const raft::Message half = message(0, 1, 0);
    const net::Fd stranger = net::udp_sender(where[1]);
    net::udp_send(stranger, reinterpret_cast<const std::uint8_t*>(&half), sizeof half);
    net::udp_send(a.socket(), reinterpret_cast<const std::uint8_t*>(&half), 0);
    int good = 0;
    const std::uint64_t end = mono_ns() + 2'000'000'000;
    while (b.stats().received + b.stats().refused < 3 && mono_ns() < end)
        b.receive([&](const raft::Message& m, const raft::Entry* e) {
            ++good;
            EXPECT_EQ(m.from, 0U);
            ASSERT_EQ(m.count, 2U);
            EXPECT_EQ(e[1].command.token, 2U);
        });
    EXPECT_EQ(good, 1);
    EXPECT_EQ(b.stats().refused, 2U);
}

TEST(ClusterNet, CanBeSlowOnPurpose) {
    const auto where = net::free_ports(2, SOCK_DGRAM);
    PeerTrouble slow;
    slow.delay = 1000;
    PeerNet a(where, 0, slow), b(where, 1, {});
    a.send(message(0, 1, 0), nullptr, 5000);
    EXPECT_EQ(a.send_late(5500), 6000U);  // when to come back
    EXPECT_FALSE(b.receive([](const raft::Message&, const raft::Entry*) {}));
    EXPECT_EQ(a.send_late(6000), 0U);
    int got = 0;
    const std::uint64_t end = mono_ns() + 2'000'000'000;
    while (got == 0 && mono_ns() < end) b.receive([&](const raft::Message&, const raft::Entry*) { ++got; });
    EXPECT_EQ(got, 1);
}

// ---------------- three copies in this thread ----------------

struct ClusterRig {
    Folder folder;
    std::vector<net::Endpoint> peers, orders, retransmit, feed;
    std::vector<std::unique_ptr<ClusterExchange>> copies{3};
    bool first = true;

    ClusterRig()
        : peers(net::free_ports(3, SOCK_DGRAM)), orders(net::free_ports(3, SOCK_STREAM)),
          retransmit(net::free_ports(3, SOCK_DGRAM)), feed(net::free_ports(2, SOCK_DGRAM)) {
        for (std::size_t n = 0; n < 3; ++n) start(n);
        first = false;
    }
    void start(std::size_t n) {
        ClusterExchangeConfig c;
        c.members = peers;
        c.tcp = orders[n];
        c.retransmit = retransmit[n];
        c.feed_a = feed[0];
        c.feed_b = feed[1];
        c.node.raft.id = static_cast<raft::NodeId>(n);
        c.node.shared.max_orders = 1000;
        c.node.shared.max_open_per_account = 100;
        c.node.shared.journal_capacity = 1 << 14;
        c.node.shared.history_messages = 1 << 14;
        c.node.shared.report_history = 1 << 10;
        c.node.session_timeout_ms = 2000;
        c.journal.path = folder.path + "/" + std::to_string(n);
        c.journal.create = first;
        copies[n] = std::make_unique<ClusterExchange>(c);
    }
    int leader() const {
        for (std::size_t n = 0; n < 3; ++n)
            if (copies[n] && copies[n]->node().ready()) return static_cast<int>(n);
        return -1;
    }
    // Turns everything until `ok`, at most 20 seconds.
    bool run(const std::function<void()>& also, const std::function<bool()>& ok) {
        const std::uint64_t end = mono_ns() + 20'000'000'000;
        while (!ok()) {
            if (mono_ns() > end) return false;
            for (auto& c : copies)
                if (c) c->poll();
            also();
        }
        return true;
    }
};

TEST(ClusterSystem, AClientFindsTheNextLeaderAndLosesNothing) {
    ClusterRig rig;
    ClusterClient client(rig.orders, {.account = 1, .keep_orders = true});
    std::vector<net::ExecReport> got;
    const auto poll = [&] { client.poll([&](const net::ExecReport& r) { if (r.number != 0) got.push_back(r); }); };
    ASSERT_TRUE(rig.run(poll, [&] { return client.ready(); }));
    const auto dead = static_cast<std::size_t>(client.copy());
    EXPECT_EQ(static_cast<int>(dead), rig.leader());

    for (std::uint64_t t = 1; t <= 10; ++t) ASSERT_TRUE(client.send_new(t, 0, Side::Buy, OrdType::Limit, 10, 1'000'000));
    ASSERT_TRUE(rig.run(poll, [&] { return got.size() >= 5; }));
    rig.copies[dead].reset();
    for (std::uint64_t t = 11; t <= 20; ++t) ASSERT_TRUE(client.send_new(t, 0, Side::Buy, OrdType::Limit, 10, 1'000'000));
    ASSERT_TRUE(rig.run(poll, [&] { return got.size() == 20; }));
    EXPECT_EQ(client.switches(), 1U);
    EXPECT_NE(client.copy(), static_cast<int>(dead));
    for (std::size_t i = 0; i < 20; ++i) {
        EXPECT_EQ(got[i].kind, net::ExecKind::Accepted);
        EXPECT_EQ(got[i].token, i + 1);
        EXPECT_EQ(got[i].number, i + 1);
    }

    // The dead one comes back and gets the same books.
    rig.start(dead);
    ASSERT_TRUE(rig.run(poll, [&] {
        for (const auto& c : rig.copies)
            if (c->node().replica().applied() != rig.copies[0]->node().raft().commit()) return false;
        return rig.copies[0]->node().raft().commit() > 20;
    }));
    for (const auto& c : rig.copies) {
        EXPECT_EQ(c->node().replica().engine().pool().live(), 20U);
        EXPECT_EQ(c->node().replica().hash(), rig.copies[0]->node().replica().hash());
    }
}

TEST(ClusterSystem, WithOneCopyLeftTradingStops) {
    ClusterRig rig;
    ClusterClient client(rig.orders, {.account = 1, .keep_orders = true});
    std::size_t got = 0;
    const auto poll = [&] { client.poll([&](const net::ExecReport& r) { got += r.number != 0; }); };
    ASSERT_TRUE(rig.run(poll, [&] { return client.ready(); }));
    const auto last = static_cast<std::size_t>(client.copy());
    rig.copies[(last + 1) % 3].reset();
    rig.copies[(last + 2) % 3].reset();
    ASSERT_TRUE(client.send_new(1, 0, Side::Buy, OrdType::Limit, 10, 1'000'000));
    const std::uint64_t end = mono_ns() + 1'500'000'000;
    ASSERT_TRUE(rig.run(poll, [&] { return mono_ns() > end; }));
    EXPECT_EQ(got, 0U);
    EXPECT_EQ(rig.leader(), -1);
    EXPECT_FALSE(client.ready());
    EXPECT_TRUE(client.connected());  // it keeps looking
    rig.start((last + 1) % 3);        // two of three: enough
    ASSERT_TRUE(rig.run(poll, [&] { return got == 1; }));
}

TEST(ClusterSystem, TheMarketMakerTradesOnAcrossATakeover) {
    ClusterRig rig;
    TraderConfig tc;
    tc.feed_a = rig.feed[0];
    tc.feed_b = rig.feed[1];
    tc.login = {.account = 1};
    BasicTrader<ClusterClient> trader(tc);
    trader.connect(rig.orders, rig.retransmit);
    ClusterClient other(rig.orders, {.account = 2, .keep_orders = true});
    std::uint64_t token = 0, fills = 0, at = 0;
    const auto all = [&] {
        trader.poll();
        other.poll([&](const net::ExecReport& r) { fills += r.kind == net::ExecKind::Fill; });
        if (mono_ns() < at || !other.ready()) return;
        at = mono_ns() + 1'000'000;
        ++token;
        if (token < 4)  // a market to start from
            other.send_new(token, 0, token % 2 ? Side::Buy : Side::Sell, OrdType::Limit, 100, token % 2 ? 1'490'000 : 1'510'000);
        else
            other.send_new(token, 0, token % 2 ? Side::Buy : Side::Sell, OrdType::Ioc, 1, token % 2 ? 1'505'000 : 1'495'000);
    };
    ASSERT_TRUE(rig.run(all, [&] { return fills >= 5; }));
    rig.copies[static_cast<std::size_t>(rig.leader())].reset();
    const std::uint64_t before = fills;
    ASSERT_TRUE(rig.run(all, [&] { return fills >= before + 5 && rig.leader() >= 0; }));
    EXPECT_TRUE(trader.orders().connected());
}

}  // namespace
