// The journal must give back exactly what was written, and refuse broken files.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "le/baseline/order_flow.hpp"
#include "le/exchange/journal.hpp"
#include "le/match/matching_engine.hpp"

namespace {
using namespace le;
namespace fs = std::filesystem;

class Journal : public testing::Test {
protected:
    void SetUp() override {
        const auto* info = testing::UnitTest::GetInstance()->current_test_info();
        path_ = (fs::temp_directory_path() /
                 ("le_" + std::to_string(::getpid()) + "_" + info->name() + ".journal"))
                    .string();
        fs::remove(path_);
    }
    void TearDown() override { fs::remove(path_); }

    void write_some(std::uint64_t n) {
        JournalWriter w(path_, 2, 100, 1000);
        for (std::uint64_t i = 1; i <= n; ++i) {
            Command c;
            c.token = i;
            ASSERT_TRUE(w.append(c));
        }
    }
    void poke(std::streamoff at, char value) {
        std::fstream f(path_, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(at);
        f.put(value);
    }
    std::string path_;
};

TEST_F(Journal, ReplayRebuildsTheSameState) {
    constexpr std::size_t kSymbols = 3;
    constexpr std::uint32_t kOrders = 1500;  // small, so that BookFull happens too
    MatchingEngine live(kSymbols, kOrders);
    std::vector<Command> sent;
    {
        JournalWriter w(path_, kSymbols, kOrders, 60'000);
        OrderFlow flow({.seed = 21, .symbols = kSymbols, .target_live = 1600, .wild = 0.05, .weird = 0.2});
        for (int i = 0; i < 50'000; ++i) {
            const Command c = flow.next();
            sent.push_back(c);
            ASSERT_TRUE(w.append(c));
            live.process(c, [&](const Event& e) { flow.observe(e); });
        }
        EXPECT_EQ(w.count(), 50'000U);
    }
    EXPECT_EQ(fs::file_size(path_), kJournalDataOffset + 50'000 * sizeof(JournalRecord));  // tail given back

    const JournalReader r(path_);
    ASSERT_EQ(r.n_symbols(), kSymbols);
    ASSERT_EQ(r.max_orders(), kOrders);
    ASSERT_EQ(r.records().size(), sent.size());
    for (std::size_t i = 0; i < sent.size(); ++i)
        ASSERT_EQ(0, std::memcmp(&r.records()[i].command, &sent[i], sizeof(Command))) << i;
    for (int run = 0; run < 2; ++run) {
        MatchingEngine again(r.n_symbols(), r.max_orders());
        for (const auto& rec : r.records()) replay_command(again, rec.command, [](const Event&) {});
        EXPECT_EQ(again.state_hash(), live.state_hash());
        EXPECT_EQ(again.pool().live(), live.pool().live());
    }
}

// What a reader finds if the writer dies: no destructor ran, the file has its
// full preallocated size, and the count tells how much of it is real.
TEST_F(Journal, ReadableWhileTheWriterIsStillOpen) {
    JournalWriter w(path_, 1, 10, 1000);
    Command c;
    for (c.token = 1; c.token <= 7; ++c.token) ASSERT_TRUE(w.append(c));
    const JournalReader r(path_);
    ASSERT_EQ(r.records().size(), 7U);
    EXPECT_EQ(r.records()[6].command.token, 7U);
}

TEST_F(Journal, FullIsReportedAndNothingIsOverwritten) {
    {
        JournalWriter w(path_, 1, 10, 3);
        Command c;
        for (c.token = 1; c.token <= 3; ++c.token) ASSERT_TRUE(w.append(c));
        EXPECT_FALSE(w.append(c));
        EXPECT_FALSE(w.append(c));
        EXPECT_EQ(w.count(), 3U);
    }
    const JournalReader r(path_);
    ASSERT_EQ(r.records().size(), 3U);
    EXPECT_EQ(r.records()[2].command.token, 3U);
}

TEST_F(Journal, NeverOverwritesAnExistingFile) {
    write_some(5);
    EXPECT_THROW(JournalWriter(path_, 1, 10, 3), std::system_error);
    EXPECT_EQ(JournalReader(path_).records().size(), 5U);
}

TEST_F(Journal, EmptyJournalIsValid) {
    write_some(0);
    EXPECT_TRUE(JournalReader(path_).records().empty());
}

TEST_F(Journal, MissingFile) { EXPECT_THROW(JournalReader{path_}, std::system_error); }

TEST_F(Journal, TruncatedFilesAreRefused) {
    write_some(10);
    const auto full = fs::file_size(path_);
    for (const std::uintmax_t size : {full - 1, full - sizeof(JournalRecord), std::uintmax_t{4096},
                                      std::uintmax_t{4095}, std::uintmax_t{100}, std::uintmax_t{0}}) {
        fs::resize_file(path_, size);
        EXPECT_THROW(JournalReader{path_}, std::runtime_error) << size;
    }
}

TEST_F(Journal, EveryCorruptHeaderFieldIsNoticed) {
    write_some(10);
    for (const std::size_t at :
         {offsetof(JournalHeader, magic), offsetof(JournalHeader, version),
          offsetof(JournalHeader, record_size), offsetof(JournalHeader, n_symbols),
          offsetof(JournalHeader, max_orders), offsetof(JournalHeader, symbols_tag),
          offsetof(JournalHeader, checksum),
          offsetof(JournalHeader, count) + 3}) {
        std::ifstream f(path_, std::ios::binary);
        f.seekg(static_cast<std::streamoff>(at));
        const char old = static_cast<char>(f.get());
        poke(static_cast<std::streamoff>(at), static_cast<char>(old ^ 0x5A));
        EXPECT_THROW(JournalReader{path_}, std::runtime_error) << "offset " << at;
        poke(static_cast<std::streamoff>(at), old);
        EXPECT_NO_THROW(JournalReader{path_}) << "offset " << at;
    }
}

// ---------------- damaged ends ----------------

TEST_F(Journal, EveryChangedBitOfARecordIsNoticed) {
    write_some(5);
    for (std::size_t bit = 0; bit < 8 * sizeof(JournalRecord); ++bit) {
        const auto at = static_cast<std::streamoff>(kJournalDataOffset + 2 * sizeof(JournalRecord) + bit / 8);
        std::ifstream f(path_, std::ios::binary);
        f.seekg(at);
        const char old = static_cast<char>(f.get());
        poke(at, static_cast<char>(old ^ (1 << (bit % 8))));
        EXPECT_THROW(JournalReader{path_}, std::runtime_error) << "bit " << bit;
        const JournalReader r(path_, JournalTail::Cut);
        EXPECT_EQ(r.records().size(), 2U);
        EXPECT_EQ(r.lost(), 3U);
        EXPECT_FALSE(r.clean());
        poke(at, old);
    }
    EXPECT_TRUE(JournalReader(path_).clean());
}

TEST_F(Journal, ContinuesAfterTheLastGoodRecord) {
    write_some(10);
    poke(static_cast<std::streamoff>(kJournalDataOffset + 6 * sizeof(JournalRecord)), 0x55);
    {
        const JournalReader r(path_, JournalTail::Cut);
        JournalWriter w(r, 20);
        EXPECT_EQ(w.count(), 6U);
        EXPECT_FALSE(JournalReader(path_).clean());  // open for writing
        Command c;
        c.token = 100;
        ASSERT_TRUE(w.append(c));
        // Records 8 to 10 of the old run were fine. They must not come back now.
        EXPECT_EQ(JournalReader(path_, JournalTail::Cut).records().size(), 7U);
    }
    const JournalReader r(path_);
    ASSERT_EQ(r.records().size(), 7U);
    EXPECT_EQ(r.records()[5].command.token, 6U);
    EXPECT_EQ(r.records()[6].command.token, 100U);
    EXPECT_TRUE(r.clean());
    EXPECT_EQ(fs::file_size(path_), kJournalDataOffset + 7 * sizeof(JournalRecord));
}

TEST_F(Journal, ACutFileCanBeContinuedToo) {
    write_some(10);
    fs::resize_file(path_, kJournalDataOffset + 4 * sizeof(JournalRecord) + 13);
    const JournalReader r(path_, JournalTail::Cut);
    EXPECT_EQ(r.records().size(), 4U);
    EXPECT_EQ(r.lost(), 6U);
}

TEST_F(Journal, OnlyOneProcessMayWrite) {
    JournalWriter w(path_, 1, 10, 100);
    Command c;
    ASSERT_TRUE(w.append(c));
    const JournalReader r(path_, JournalTail::Cut);
    EXPECT_THROW(JournalWriter(r, 100), std::system_error);
    ASSERT_TRUE(w.append(c));
    EXPECT_EQ(JournalReader(path_).records().size(), 2U);
}
}  // namespace
