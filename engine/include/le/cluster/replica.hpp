#pragma once
// The part of a cluster exchange that must be EQUAL on every copy: books, accounts,
// replies and market data. It changes only through apply(), which takes the agreed
// list one entry at a time. It reads no clock and no random numbers and never asks
// who leads. So copies that applied the same entries are the same, byte for byte.
#include <algorithm>
#include <bit>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "le/exchange/accounts.hpp"
#include "le/exchange/event_reports.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/exchange/journal.hpp"
#include "le/match/matching_engine.hpp"
#include "le/memory/id_map.hpp"
#include "le/net/mold_udp.hpp"
#include "le/raft/types.hpp"

namespace le::cluster {

// Entries that are not for the engine, next to kNoteKeepOrders.
inline constexpr CmdType kNoteNewLeader{102};  // first entry of every leader. token = its clock in ms
inline constexpr CmdType kNoteCancelAll{103};  // cancel every order of `owner`: it is gone

struct ReplicaConfig {  // must be the same on every copy, or they would disagree
    std::vector<std::string> symbols{"AAPL", "MSFT", "NVDA", "AMZN"};
    std::vector<AccountConfig> accounts;  // empty = open house, as in ExchangeConfig
    std::uint32_t max_orders = 1U << 20;
    std::uint32_t max_open_per_account = 16'384;
    std::uint64_t journal_capacity = 1U << 22;  // entries
    std::uint32_t report_history = 1U << 16;    // reports kept per account, power of two
    std::size_t history_messages = 1 << 20;     // market data kept, power of two

    // Travels with every message between the copies: other settings, no conversation.
    // The secrets are left out, so the network does not see anything made from them.
    std::uint64_t fingerprint(std::uint32_t nodes) const {
        std::uint64_t h = 0xcbf29ce484222325ULL;
        const auto mix = [&h](std::uint64_t v) { h = (h ^ v) * 0x100000001b3ULL; h ^= h >> 29; };
        for (const std::string& s : symbols) {
            for (const char c : s) mix(static_cast<unsigned char>(c));
            mix(256);
        }
        for (const AccountConfig& a : accounts) mix(a.id), mix(a.is_operator);
        for (const std::uint64_t v : {std::uint64_t{max_orders}, std::uint64_t{max_open_per_account},
                                      journal_capacity, std::uint64_t{report_history},
                                      std::uint64_t{nodes}})
            mix(v);
        return h;
    }
};

// The newest reports of one account, numbered 1, 2, 3...
class ReportLog {
public:
    explicit ReportLog(std::uint32_t limit) : limit_(limit) {}
    net::ExecReport& push(const net::ExecReport& r) {
        if (LE_UNLIKELY(kept() == slots_.size() && slots_.size() < limit_)) grow();
        net::ExecReport& s = slots_[last_ & (slots_.size() - 1)];
        s = r;
        s.number = ++last_;
        return s;
    }
    std::uint32_t last() const noexcept { return last_; }
    std::uint32_t oldest() const noexcept { return last_ - kept() + 1; }
    const net::ExecReport& operator[](std::uint32_t n) const noexcept {
        return slots_[(n - 1) & (slots_.size() - 1)];
    }

private:
    std::uint32_t kept() const noexcept {
        return std::min(last_, static_cast<std::uint32_t>(slots_.size()));
    }
    LE_COLD void grow() {  // most accounts are quiet, so start small
        std::vector<net::ExecReport> bigger(slots_.empty() ? 16 : slots_.size() * 2);
        for (std::uint32_t n = oldest(); n <= last_; ++n) bigger[(n - 1) & (bigger.size() - 1)] = (*this)[n];
        slots_ = std::move(bigger);
    }
    std::vector<net::ExecReport> slots_;
    std::uint32_t limit_, last_ = 0;
};

struct Account : AccountOrders {
    OwnerId id = 0;
    const std::string* secret = nullptr;  // null = open house
    bool keep_orders = false;
    std::uint32_t last_request = 0;       // agreed and done
    ReportLog reports;
    // Not shared: only the copy that leads uses these.
    int seat = -1;                        // the connection it is logged in on
    std::uint32_t proposed = 0;           // newest request this leader put into the list
    raft::Index last_entry = 0;           // newest entry this leader added about the account
    explicit Account(std::uint32_t report_history) : reports(report_history) {}
};

// `Host` provides void on_report(Account&, const net::ExecReport&).
template <class Host, raft::Bug kBug = raft::Bug::None>
class Replica {
public:
    static constexpr std::size_t kMaxAccounts = 4096;

    Replica(const ReplicaConfig& cfg, Host& host)
        : cfg_(cfg), host_(host), engine_(cfg.symbols.size(), cfg.max_orders),
          reports_(*this, cfg.max_orders), history_(cfg.history_messages) {
        if (cfg.symbols.empty() || cfg.symbols.size() > 65'534)
            throw std::invalid_argument("exchange needs 1 to 65534 symbols");
        if (cfg.journal_capacity <= cfg.max_orders)
            throw std::invalid_argument("journal capacity must be larger than max orders");
        if (!std::has_single_bit(cfg.report_history) || cfg.report_history < 16)
            throw std::invalid_argument("report history must be a power of two, at least 16");
        for (const std::string& s : cfg.symbols) names_.push_back(pad_ticker(s));
        check_accounts(cfg_.accounts);
        for (const AccountConfig& a : cfg_.accounts)
            if (add_account(a.id, &a) == nullptr) throw std::invalid_argument("too many accounts");
    }
    Replica(const Replica&) = delete;
    Replica& operator=(const Replica&) = delete;

    void apply(const raft::Entry& e) {
        ++applied_;
        Command c = e.command;
        if (LE_UNLIKELY(c.type == kNoteNewLeader)) {
            if (applied_ == 1) open_day(c);
            return;
        }
        // The new leader's clock may be a little behind the old one's. Time on the feed
        // must not run backwards. (A jump of half a day is midnight, not a slow clock.)
        if (c.ts < last_ts_ && last_ts_ - c.ts < 43'200'000'000'000ULL) c.ts = last_ts_;
        last_ts_ = c.ts;
        Account* a = account_of(c.owner);
        if (LE_UNLIKELY(a == nullptr)) {
            if (!open_house() || c.owner == kOperator) return;
            if ((a = add_account(c.owner, nullptr)) == nullptr) return;
        }
        if (LE_LIKELY(e.request != 0)) {
            // The last line of defence against trading twice. It works on every copy in
            // the same way, whatever a leader did wrong before it.
            if (kBug != raft::Bug::NoRequestNumbers && e.request != a->last_request + 1) {
                ++skipped_;
                return;
            }
            a->last_request = e.request;
        }
        if (LE_UNLIKELY(c.type == kNoteKeepOrders)) {
            a->keep_orders = c.qty != 0;
        } else if (LE_UNLIKELY(c.type == kNoteCancelAll)) {
            cancel_all(*a, c);
        } else {
            run(*a, c);
        }
    }

    raft::Index applied() const noexcept { return applied_; }
    const MatchingEngine& engine() const noexcept { return engine_; }
    const std::vector<Stock8>& names() const noexcept { return names_; }
    bool open_house() const noexcept { return cfg_.accounts.empty(); }
    OpenOrders& open() noexcept { return reports_.open(); }
    std::uint64_t skipped() const noexcept { return skipped_; }  // resent, and rightly ignored

    // Account by its id, as in the login. Null = unknown.
    Account* find(OwnerId id) noexcept {
        const std::uint32_t i = account_index_.find(id);
        return i != 0 ? accounts_[i - 1].get() : nullptr;
    }
    const std::vector<std::unique_ptr<Account>>& accounts() const noexcept { return accounts_; }

    // Market data. Every copy numbers the same messages in the same way, so a new
    // leader simply goes on, and any copy can answer a request for a lost one.
    const net::MoldHistory& history() const noexcept { return history_; }
    bool day_open() const noexcept { return applied_ != 0; }
    const net::MoldSession& session() const noexcept { return session_; }

    // Fingerprint of everything. Slow: for tests and for the end of a run.
    std::uint64_t hash() const {
        std::uint64_t h = engine_.state_hash();
        const auto mix = [&h](const void* p, std::size_t n) {
            const auto* b = static_cast<const unsigned char*>(p);
            for (std::size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001b3ULL;
        };
        mix(session_.data(), session_.size());
        for (std::uint64_t s = history_.oldest(); s < history_.next(); ++s)
            mix(history_[s].data, history_[s].len);
        std::vector<const Account*> sorted;  // the order of creation is no difference
        for (const auto& a : accounts_) sorted.push_back(a.get());
        std::sort(sorted.begin(), sorted.end(), [](auto* x, auto* y) { return x->id < y->id; });
        for (const Account* a : sorted) {
            const std::uint32_t v[] = {a->id, a->last_request, a->keep_orders, a->open.count,
                                       a->reports.last()};
            mix(v, sizeof v);
            for (std::uint32_t n = a->reports.oldest(); n <= a->reports.last(); ++n)
                mix(&a->reports[n], sizeof(net::ExecReport));
        }
        return h;
    }
    void set_wrong_clock(std::uint64_t ms) noexcept { wrong_clock_ = ms; }  // Bug::LocalClock

private:
    friend class EventReports<Replica>;

    void run(Account& a, const Command& c) {
        // Refusals that the single exchange makes before the queue. Here they are part
        // of the agreed story: the client counted the request, so every copy must too.
        const bool for_operator = c.type == CmdType::StartAuction || c.type == CmdType::Uncross;
        if (LE_UNLIKELY(a.owner == kOperator && !for_operator))
            return refuse(a, c, Reason::NotAllowed);
        if (LE_UNLIKELY(c.type != CmdType::Cancel &&
                        applied_ + cfg_.max_orders > cfg_.journal_capacity))
            return refuse(a, c, net::kJournalFull);
        if (LE_UNLIKELY(c.type == CmdType::New && a.open.count >= cfg_.max_open_per_account))
            return refuse(a, c, net::kTooManyOrders);
        match(a, c);
    }
    LE_INLINE void match(Account& a, const Command& c) {
        ++a.in_flight;
        engine_.process(c, [this](const Event& e) {
            encode_event(e, names_, match_no_,
                         [this](const std::uint8_t* m, std::size_t n) { history_.push(m, n); });
            reports_.on_event(e);
        });
    }
    LE_COLD void refuse(Account& a, const Command& c, Reason why) {
        net::ExecReport r;
        r.kind = net::ExecKind::Rejected;
        r.reason = why;
        r.token = c.token;
        r.order_id = c.order_id;
        r.symbol = c.symbol;
        r.side = c.side;
        r.price = c.price;
        r.last_qty = c.qty;
        report(a, r);
    }
    LE_COLD void cancel_all(Account& a, const Command& note) {
        std::vector<OrderId> ids;  // newest first. Matching changes the list, so copy it
        reports_.open().for_each(a.open, [&](const OpenOrder& o) { ids.push_back(o.id); });
        Command c;
        c.type = CmdType::Cancel;
        c.owner = a.owner;
        c.ts = note.ts;
        for (const OrderId id : ids) {
            c.order_id = id;
            match(a, c);
        }
    }
    // Name and opening messages of the feed. A machine's own clock would give every
    // copy another name, and receivers would throw the new leader's messages away.
    // So name and time come from the first entry of the shared journal.
    void open_day(const Command& first) {
        std::uint64_t ms = kBug == raft::Bug::LocalClock ? wrong_clock_ : first.token;
        for (std::size_t i = session_.size(); i-- > 0; ms /= 10)
            session_[i] = static_cast<char>('0' + ms % 10);
        last_ts_ = first.ts;
        std::uint8_t m[itch::kMaxMessage];
        history_.push(m, itch::encode_system(m, 'O', first.ts));
        for (std::size_t s = 0; s < names_.size(); ++s)
            history_.push(m, itch::encode_directory(m, locate_of(static_cast<SymbolId>(s)),
                                                    names_[s].data(), first.ts));
    }

    LE_INLINE Account* account_of(OwnerId owner) noexcept {
        return LE_UNLIKELY(owner == kOperator) ? operator_ : find(owner);
    }
    Account* add_account(OwnerId id, const AccountConfig* config) {
        if (accounts_.size() == kMaxAccounts) return nullptr;
        auto a = std::make_unique<Account>(cfg_.report_history);
        a->id = id;
        a->owner = config && config->is_operator ? kOperator : id;
        a->secret = config ? &config->secret : nullptr;
        accounts_.push_back(std::move(a));
        account_index_.insert(id, static_cast<std::uint32_t>(accounts_.size()));
        if (accounts_.back()->owner == kOperator) operator_ = accounts_.back().get();
        return accounts_.back().get();
    }
    LE_INLINE void report(AccountOrders& orders, const net::ExecReport& r) {
        Account& a = static_cast<Account&>(orders);
        host_.on_report(a, a.reports.push(r));
    }

    const ReplicaConfig cfg_;
    Host& host_;
    std::vector<Stock8> names_;
    MatchingEngine engine_;
    EventReports<Replica> reports_;
    std::vector<std::unique_ptr<Account>> accounts_;
    IdMap account_index_{kMaxAccounts};
    Account* operator_ = nullptr;
    net::MoldHistory history_;
    net::MoldSession session_{};
    std::uint64_t match_no_ = 0;
    raft::Index applied_ = 0;
    std::uint64_t last_ts_ = 0;
    std::uint64_t skipped_ = 0;
    std::uint64_t wrong_clock_ = 0;
};

}  // namespace le::cluster
