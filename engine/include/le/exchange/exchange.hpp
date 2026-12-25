#pragma once
// The exchange process: gateway + matching engine + market data publisher.
//
//   clients --TCP--> [IO thread] --Command queue--> [matching thread]
//   clients <--TCP-- [IO thread] <---Event queue--- [matching thread] --> journal
//                        |
//                        +--> MoldUDP64 feed A, feed B, retransmissions
//
// The matching thread makes no system calls on its normal path. Exceptions: the
// first order on one side of a stock maps that side's price table, and touching
// a page for the first time (table, journal) can fault into the kernel.
//
// Everything is also callable step by step (io_poll / match_poll) from a single
// thread, which is how the tests get repeatable runs.
#include <sys/epoll.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"
#include "le/common/thread.hpp"
#include "le/common/token_bucket.hpp"
#include "le/concurrent/spsc_queue.hpp"
#include "le/exchange/accounts.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/exchange/journal.hpp"
#include "le/exchange/open_orders.hpp"
#include "le/match/matching_engine.hpp"
#include "le/memory/id_map.hpp"
#include "le/net/mold_udp.hpp"
#include "le/net/order_entry.hpp"
#include "le/net/socket.hpp"

namespace le {

struct ExchangeConfig {
    net::Endpoint tcp{"127.0.0.1", 0};         // order entry
    net::Endpoint feed_a{"239.192.0.1", 31001};
    net::Endpoint feed_b{"239.192.0.2", 31002};
    net::Endpoint retransmit{"127.0.0.1", 0};  // UDP, answers gap requests
    std::string interface_ip = "127.0.0.1";    // network card for multicast
    std::vector<std::string> symbols{"AAPL", "MSFT", "NVDA", "AMZN"};
    // Empty = open house: any account id except 0 gets in with any secret. Only
    // for tests and demos on one machine.
    std::vector<AccountConfig> accounts;
    std::uint32_t max_orders = 1U << 20;
    std::uint32_t max_open_per_account = 16'384;
    double messages_per_second = 200'000;  // per connection; 0 = no limit
    std::uint32_t message_burst = 20'000;  // may come back to back
    std::uint32_t session_timeout_ms = 5'000;  // a client silent for this long is cut off
    std::size_t session_output_bytes = 1 << 20;  // slower clients than this get cut off
    std::size_t history_messages = 1 << 20;      // power of two, 64 bytes each
    std::string journal_path;                    // empty = no journal
    // Commands, 64 bytes each. The last max_orders of them are kept for cancels.
    std::uint64_t journal_capacity = 1U << 22;
    bool recover = false;  // go on from an existing journal instead of refusing it
    std::uint64_t heartbeat_ns = 100'000'000;
    std::uint32_t drop_a_every = 0;  // chaos: do not send every n-th packet on feed A
    std::uint32_t drop_b_every = 0;
    int io_cpu = -1, match_cpu = -1;  // -1 = not pinned
};

class Exchange {
public:
    static constexpr std::uint32_t kMaxSessions = 16;
    static constexpr std::size_t kQueue = 1 << 16;

    struct IoStats {
        std::uint64_t commands = 0, reports = 0;
        std::uint64_t messages = 0, packets = 0;  // market data, counted once for A+B
        std::uint64_t dropped_a = 0, dropped_b = 0;
        std::uint64_t retransmit_requests = 0, retransmitted = 0;
        std::uint64_t sessions = 0, refused_sessions = 0;
        std::uint64_t slow_consumers = 0, protocol_errors = 0;
        std::uint64_t logins = 0, rejected_logins = 0, timeouts = 0;
    };
    struct Recovery {  // what happened at startup
        bool done = false;        // false = started with empty books
        bool clean = true;        // the last run closed the journal properly
        std::uint64_t commands = 0;
        std::uint64_t lost = 0;   // damaged records that were cut off
        std::uint32_t kept = 0, cancelled = 0;  // resting orders
    };

    explicit Exchange(const ExchangeConfig& cfg)
        : cfg_(cfg),
          names_(padded_names(cfg.symbols)),
          engine_(cfg.symbols.size(), cfg.max_orders),
          commands_(std::make_unique<SpscQueue<Command, kQueue>>()),
          events_(std::make_unique<SpscQueue<Event, kQueue>>()),
          history_(cfg.history_messages),
          mold_session_(new_mold_session()),
          packetizer_(mold_session_),
          feed_a_(net::udp_sender(cfg.feed_a, cfg.interface_ip)),
          feed_b_(net::udp_sender(cfg.feed_b, cfg.interface_ip)),
          retransmit_(net::udp_receiver(cfg.retransmit)),
          listener_(net::tcp_listen(cfg.tcp)),
          epoll_(epoll_create1(EPOLL_CLOEXEC)),
          open_(cfg.max_orders) {
        if (!epoll_) net::throw_errno("epoll_create1");
        if (!cfg.journal_path.empty() && cfg.journal_capacity <= cfg.max_orders)
            throw std::invalid_argument("journal capacity must be larger than max orders");
        check_accounts(cfg.accounts);
        accounts_.reserve(kMaxAccounts);  // never grows, so pointers to accounts stay valid
        for (const AccountConfig& a : cfg_.accounts)
            if (add_account(a.id, &a) == nullptr) throw std::invalid_argument("too many accounts");
        in_auction_.resize(cfg.symbols.size());
        backlog_.reserve(4096);
        if (!cfg.journal_path.empty()) open_journal();
        watch(listener_, kListenerKey);
        watch(retransmit_, kRetransmitKey);
        const auto to_ticks = [](double ns) { return static_cast<std::uint64_t>(ns / ns_per_tick()); };
        heartbeat_ticks_ = to_ticks(static_cast<double>(cfg.heartbeat_ns));
        beat_ticks_ = to_ticks(cfg.session_timeout_ms * 1e6 / net::kMissedBeats);
        last_beat_ = ticks();
        publish_opening();
    }
    ~Exchange() { stop(); }
    Exchange(const Exchange&) = delete;
    Exchange& operator=(const Exchange&) = delete;

    std::uint16_t tcp_port() const { return net::local_port(listener_); }
    std::uint16_t retransmit_port() const { return net::local_port(retransmit_); }

    void start() {
        if (io_thread_.joinable()) return;
        stop_io_ = stop_match_ = match_done_ = false;
        match_thread_ = std::thread([this] {
            (void)pin_this_thread(cfg_.match_cpu);
            // Read the flag first: once it is set nothing new arrives, so an
            // idle poll AFTER that really means everything is processed.
            for (;;) {
                const bool stopping = stop_match_.load(std::memory_order_acquire);
                if (match_poll()) continue;
                if (stopping && backlog_.empty()) break;
                cpu_relax();
            }
            match_done_.store(true, std::memory_order_release);
        });
        io_thread_ = std::thread([this] {
            (void)pin_this_thread(cfg_.io_cpu);
            while (!stop_io_.load(std::memory_order_relaxed))
                if (!io_poll()) cpu_relax();
        });
    }

    // Finishes everything already accepted, tells the feed the session is over.
    void stop() {
        if (!io_thread_.joinable()) return;
        stop_io_.store(true, std::memory_order_relaxed);
        io_thread_.join();
        // The IO thread is gone, so this thread may take over its job and keep
        // emptying the event queue until the matching thread has finished.
        stop_match_.store(true, std::memory_order_release);
        while (!match_done_.load(std::memory_order_acquire)) drain_events();
        match_thread_.join();
        while (drain_events()) {}
        flush_sessions();
        for (int i = 0; i < 3; ++i)  // UDP may lose it, so say it three times
            packetizer_.control(net::kMoldEnd, [this](const std::uint8_t* p, std::size_t n) {
                net::udp_send(feed_a_, p, n);
                net::udp_send(feed_b_, p, n);
            });
    }

    // --- one step of the IO thread. Returns true if there was anything to do. ---
    bool io_poll() {
        // Output before input: finish what is in flight before taking more on.
        bool busy = drain_events();
        epoll_event ready[kMaxSessions + 2];
        // One system call that asks about all sockets, instead of one recv()
        // per client. Timeout 0 = never sleep.
        const int n = epoll_wait(epoll_.get(), ready, kMaxSessions + 2, 0);
        bool readable[kMaxSessions] = {};
        for (int i = 0; i < n; ++i) {
            const std::uint32_t key = ready[i].data.u32;
            if (key == kListenerKey) accept_clients();
            else if (key == kRetransmitKey) serve_retransmits();
            else readable[key] = true;
            busy = true;
        }
        // Somebody else goes first each time, and everybody gets a limited turn.
        // Otherwise one flooding client would take every free place in the queue.
        first_session_ = (first_session_ + 1) % kMaxSessions;
        for (std::uint32_t i = 0; i < kMaxSessions; ++i) {
            const std::uint32_t slot = (first_session_ + i) % kMaxSessions;
            Session& s = sessions_[slot];
            // size() != 0: bytes left over from an earlier turn.
            if (s.state != State::Free &&
                (readable[slot] || s.in.size() != 0 || s.state == State::Waiting))
                busy |= serve_session(s, readable[slot]);
        }
        if (LE_UNLIKELY(!closing_.empty())) busy |= cancel_for_closing();
        if (LE_UNLIKELY(ticks() - last_beat_ > beat_ticks_)) beat();
        flush_sessions();
        if (feed_flushed_ && ticks() - last_packet_ >= heartbeat_ticks_)
            packetizer_.control(0, [this](const std::uint8_t* p, std::size_t len) {
                send_packet(p, len);
            });
        return busy;
    }

    // --- one step of the matching thread: at most one command ---
    // Never waits for room in the event queue. What does not fit goes into
    // backlog_, and no new command starts until the backlog is gone. A blocking
    // push would hang forever if one thread drives both sides, as tests do.
    bool match_poll() {
        if (LE_UNLIKELY(!backlog_.empty()) && !drain_backlog()) return false;
        Command c;
        if (!commands_->try_pop(c)) return false;
        const std::uint64_t t0 = ticks();
        // Write-ahead: record first, then act. Otherwise a crash in between could
        // leave the world having seen a trade that the journal does not know.
        bool record_late = false;
        if (journal_) {
            const bool note = c.type == kNoteKeepOrders;  // for the journal only
            if (LE_LIKELY(journal_->remaining() > cfg_.max_orders)) (void)journal_->append(c);
            else if (c.type == CmdType::Cancel) record_late = true;
            else if (note) return true;  // no room. The old note stays valid
            else return refuse_unjournaled(c);
            if (LE_UNLIKELY(note)) return true;
        }
        engine_.process(c, [&](const Event& e) {
            // Out of room, living on the reserve: record only cancels that work.
            // Failed ones change nothing, and a flood of them would use it up.
            // This is still before anybody hears of the event.
            if (LE_UNLIKELY(record_late) && e.type == EventType::Canceled) (void)journal_->append(c);
            emit(e);
        });
        match_latency_.record(ticks() - t0);
        return true;
    }

    // The accessors below are for one-thread stepping, or after stop().
    const MatchingEngine& engine() const noexcept { return engine_; }
    const Histogram& match_latency() const noexcept { return match_latency_; }
    const IoStats& io_stats() const noexcept { return stats_; }
    std::uint64_t next_sequence() const noexcept { return history_.next(); }
    std::uint64_t journaled() const noexcept { return journal_ ? journal_->count() : 0; }
    bool journal_full() const noexcept { return journal_full_; }
    const Recovery& recovery() const noexcept { return recovery_; }
    // Connections, plus accounts whose orders are still being cancelled.
    std::uint32_t busy_sessions() const noexcept {
        auto n = static_cast<std::uint32_t>(closing_.size());
        for (const Session& s : sessions_) n += s.state != State::Free;
        return n;
    }

private:
    friend struct ExchangeProbe;  // lets a test play the engine's part, event by event
    static constexpr std::uint32_t kListenerKey = 1000, kRetransmitKey = 1001;
    static constexpr std::uint32_t kCommandsPerTurn = 256;   // per session and io_poll
    static constexpr std::size_t kEventsPerPoll = 1024;  // then give input a turn

    static constexpr std::size_t kMaxAccounts = 4096;
    // More than could be lost in the seconds the kernel may sit on written pages.
    static constexpr std::uint32_t kIdJump = 1U << 24;

    // Login: connected, has not said who it is.
    // Waiting: the login is good, but commands of the account's previous
    //          connection are still under way. Takes microseconds.
    enum class State : std::uint8_t { Free, Login, Waiting, Open };
    struct Account;
    struct Session {  // one TCP connection
        State state = State::Free;
        bool keep_orders = false;           // as asked for in the login
        bool heard = false, sent = false;   // since the last beat
        std::uint32_t missed_beats = 0;
        Account* account = nullptr;
        net::Fd fd;
        net::ByteBuffer in{1 << 14};
        net::ByteBuffer out{0};
        TokenBucket rate;
    };
    // Outlives the connection. Its orders belong to it across reconnects and restarts.
    struct Account {
        OwnerId id = 0;
        OwnerId owner = 0;                      // what the engine sees; kOperator for the operator
        const std::string* secret = nullptr;    // null = cannot log in (unless open house)
        bool keep_orders = false;               // do not cancel when the connection ends
        bool closing = false;                   // its orders are being cancelled
        Session* session = nullptr;             // at most one
        OpenOrders::List open;
        std::uint64_t in_flight = 0;            // commands sent to the engine, not finished yet
        std::vector<OrderId> to_cancel;         // closing: cancels still to be queued
    };

    static std::vector<Stock8> padded_names(const std::vector<std::string>& symbols) {
        if (symbols.empty() || symbols.size() > 65'534)
            throw std::invalid_argument("exchange needs 1 to 65534 symbols");
        std::vector<Stock8> v;
        for (const auto& s : symbols) v.push_back(pad_ticker(s));
        return v;
    }
    // A new name per run, so a receiver never mixes numbers of two runs.
    static net::MoldSession new_mold_session() {
        net::MoldSession s;
        std::uint64_t t = clock_ns(CLOCK_REALTIME) / 1'000'000;  // ms, last 10 digits
        for (std::size_t i = s.size(); i-- > 0; t /= 10) s[i] = static_cast<char>('0' + t % 10);
        return s;
    }
    void watch(const net::Fd& fd, std::uint32_t key) {
        epoll_event e{};
        e.events = EPOLLIN;
        e.data.u32 = key;
        if (epoll_ctl(epoll_.get(), EPOLL_CTL_ADD, fd.get(), &e) != 0) net::throw_errno("epoll_ctl");
    }

    // ---------------- startup: go on where the last run stopped ----------------

    std::uint64_t symbols_tag() const {
        std::uint64_t h = 0xcbf29ce484222325ULL;
        for (const Stock8& name : names_)
            for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
        return h;
    }
    void open_journal() {
        if (!cfg_.recover || !std::filesystem::exists(cfg_.journal_path)) {
            journal_.emplace(cfg_.journal_path, names_.size(), cfg_.max_orders,
                             cfg_.journal_capacity, symbols_tag());
            return;
        }
        {
            const JournalReader old(cfg_.journal_path, JournalTail::Cut);
            if (old.n_symbols() != names_.size() || old.max_orders() != cfg_.max_orders ||
                old.symbols_tag() != symbols_tag())
                throw std::invalid_argument("journal " + cfg_.journal_path +
                                            " was written with other symbols or max orders");
            recovery_ = {true, old.clean(), old.records().size(), old.lost(), 0, 0};
            if (recovery_.commands + cfg_.max_orders >= cfg_.journal_capacity)
                throw std::invalid_argument("journal " + cfg_.journal_path +
                                            " is nearly full, raise the journal capacity");
            for (const JournalRecord& r : old.records()) replay(r.command);
            journal_.emplace(old, cfg_.journal_capacity);
        }
        // A power failure can lose commands whose order ids clients have already
        // seen. Jump ahead, so that no id is ever given out a second time.
        if (!recovery_.clean) {
            Command c;
            c.type = kNoteSkipIds;
            c.qty = kIdJump;
            redo(c);
        }
        // Everybody is disconnected now, so do what a disconnect does. Accounts
        // that were removed from the accounts file cannot come back for theirs.
        std::vector<Command> cancels;
        for (const Account& a : accounts_) {
            const bool may_return = a.secret != nullptr || cfg_.accounts.empty();
            if (a.keep_orders && may_return) continue;
            open_.for_each(a.open, [&](const OpenOrder& o) {
                Command c;
                c.type = CmdType::Cancel;
                c.order_id = o.id;
                c.owner = o.owner;
                c.ts = ns_since_midnight();
                cancels.push_back(c);
            });
        }
        for (const Command& c : cancels) redo(c);
        recovery_.cancelled = static_cast<std::uint32_t>(cancels.size());
        recovery_.kept = engine_.pool().live();
    }
    void redo(const Command& c) {  // like match_poll(), but nobody is listening yet
        (void)journal_->append(c);
        replay(c);
    }
    void replay(const Command& c) {
        Account* a = account_of(c.owner);
        if (a == nullptr && c.owner != kOperator) a = add_account(c.owner, nullptr);
        if (a == nullptr && c.owner != kOperator) throw std::runtime_error("journal: too many accounts");
        if (c.type == kNoteKeepOrders) {
            if (a != nullptr) a->keep_orders = c.qty != 0;
        } else if (c.type != kNoteSkipIds && a != nullptr) {
            ++a->in_flight;
        }
        // The same bookkeeping as in live trading, only without sending anything.
        replay_command(engine_, c, [this](const Event& e) { on_private_event(e); });
    }

    // First messages of the session. Anyone who joins later asks for them again.
    void publish_opening() {
        if (names_.size() + engine_.pool().live() + 1 > cfg_.history_messages)
            throw std::invalid_argument("history must have room for all recovered orders");
        std::uint8_t m[itch::kMaxMessage];
        const std::uint64_t ts = ns_since_midnight();
        publish(m, itch::encode_system(m, 'O', ts));
        for (std::size_t s = 0; s < names_.size(); ++s)
            publish(m, itch::encode_directory(m, locate_of(static_cast<SymbolId>(s)),
                                              names_[s].data(), ts));
        // Recovered orders look to the outside like new ones, best queue place first.
        const auto put = [this](const std::uint8_t* p, std::size_t len) { publish(p, len); };
        Event e;
        e.ts = ts;
        for (std::size_t s = 0; s < names_.size(); ++s) {
            e.symbol = static_cast<SymbolId>(s);
            if (in_auction_[s]) {
                e.type = EventType::AuctionStarted;
                encode_event(e, names_, match_no_, put);
            }
            e.type = EventType::Rested;
            for (const Side side : {Side::Buy, Side::Sell})
                engine_.book(e.symbol).side(side).for_each([&](std::int32_t key, const Level& l) {
                    for (OrderIdx i = l.head; i != kNil; i = engine_.pool()[i].next) {
                        e.order_id = engine_.pool()[i].id;
                        e.qty = engine_.pool()[i].qty;  // the visible part
                        e.side = side;
                        e.price = key_to_price(side, key);
                        encode_event(e, names_, match_no_, put);
                    }
                    return true;
                });
        }
    }

    // ---------------- matching thread ----------------

    LE_INLINE void emit(const Event& e) {
        if (LE_LIKELY(backlog_.empty()) && LE_LIKELY(events_->try_push(e))) return;
        push_backlog(e);  // keeps the order: once behind, everything queues up here
    }
    LE_COLD void push_backlog(const Event& e) { backlog_.push_back(e); }
    LE_COLD bool drain_backlog() {
        while (backlog_sent_ < backlog_.size()) {
            if (!events_->try_push(backlog_[backlog_sent_])) return false;
            ++backlog_sent_;
        }
        backlog_.clear();
        backlog_sent_ = 0;
        return true;
    }
    // The journal is full except for one place per possible resting order. Clients
    // must still be able to get their orders out, so only cancels go on working.
    LE_COLD bool refuse_unjournaled(const Command& c) {
        if (!journal_full_) {
            journal_full_ = true;
            std::fprintf(stderr, "EXCHANGE HALTED: journal is full after %llu commands; "
                         "accepting only cancels from now on\n",
                         static_cast<unsigned long long>(journal_->count()));
        }
        Event e;
        e.type = EventType::Rejected;
        e.reason = net::kJournalFull;
        e.order_id = c.order_id;
        e.token = c.token;
        e.ts = c.ts;
        e.owner = c.owner;
        e.symbol = c.symbol;
        e.side = c.side;
        e.price = c.price;
        e.qty = c.qty;
        emit(e);
        return true;
    }

    // ---------------- IO thread: market data ----------------

    LE_INLINE void publish(const std::uint8_t* msg, std::size_t len) {
        ++stats_.messages;
        history_.push(msg, len);
        packetizer_.add(msg, len, [this](const std::uint8_t* p, std::size_t n) {
            send_packet(p, n);
        });
        feed_flushed_ = false;
    }
    void flush_feed() {
        if (feed_flushed_) return;
        packetizer_.flush([this](const std::uint8_t* p, std::size_t n) { send_packet(p, n); });
        feed_flushed_ = true;
    }
    void send_packet(const std::uint8_t* p, std::size_t n) {
        ++stats_.packets;
        last_packet_ = ticks();
        if (LE_UNLIKELY(cfg_.drop_a_every && stats_.packets % cfg_.drop_a_every == 0))
            ++stats_.dropped_a;
        else
            net::udp_send(feed_a_, p, n);
        if (LE_UNLIKELY(cfg_.drop_b_every && stats_.packets % cfg_.drop_b_every == 0))
            ++stats_.dropped_b;
        else
            net::udp_send(feed_b_, p, n);
    }

    void serve_retransmits() {
        for (int i = 0; i < 4; ++i) {  // bounded: a request storm must not starve orders
            std::uint8_t req[net::kMoldHeader];
            sockaddr_in from{};
            socklen_t from_len = sizeof from;
            // MSG_TRUNC: return the real datagram size, so oversized ones are noticed.
            const ssize_t n = ::recvfrom(retransmit_.get(), req, sizeof req, MSG_TRUNC,
                                         reinterpret_cast<sockaddr*>(&from), &from_len);
            if (n < 0) return;
            if (n != static_cast<ssize_t>(sizeof req)) continue;
            const net::MoldHeader h = net::read_mold_header(req);
            // Too old = overwritten in the ring. Staying silent is all we can do;
            // the client notices that its gap never closes.
            if (h.session != mold_session_ || h.sequence < history_.oldest() ||
                h.sequence >= history_.next())
                continue;
            ++stats_.retransmit_requests;
            const std::uint64_t count = std::min<std::uint64_t>(
                {h.count, net::MoldReceiver::kMaxRequest, history_.next() - h.sequence});
            net::MoldPacketizer out(mold_session_, h.sequence);
            const auto send = [&](const std::uint8_t* p, std::size_t len) {
                (void)::sendto(retransmit_.get(), p, len, MSG_NOSIGNAL, net::as_sockaddr(from),
                               from_len);
            };
            for (std::uint64_t s = h.sequence; s < h.sequence + count; ++s)
                out.add(history_[s].data, history_[s].len, send);
            out.flush(send);
            stats_.retransmitted += count;
        }
    }

    // ---------------- IO thread: events out ----------------

    bool drain_events() {
        Event e;
        for (std::size_t n = 0; n < kEventsPerPoll; ++n) {
            if (!events_->try_pop(e)) {
                // "Natural batching": while events keep coming they share packets,
                // and the moment the queue is empty we send. No timer, so a lone
                // message is never delayed.
                flush_feed();
                return n != 0;
            }
            on_event(e);
        }
        flush_feed();  // the feed never lags behind the replies sent after this
        return true;
    }

    Account* account_of(OwnerId owner) noexcept {
        if (LE_UNLIKELY(owner == kOperator)) return operator_;
        const std::uint32_t i = account_index_.find(owner);
        return LE_LIKELY(i != 0) ? &accounts_[i - 1] : nullptr;
    }
    // `config` = null: known only from the journal, or open house.
    Account* add_account(OwnerId id, const AccountConfig* config) {
        if (accounts_.size() == kMaxAccounts) return nullptr;
        Account a;
        a.id = id;
        a.owner = config && config->is_operator ? kOperator : id;
        a.secret = config ? &config->secret : nullptr;
        accounts_.push_back(std::move(a));
        account_index_.insert(id, static_cast<std::uint32_t>(accounts_.size()));
        if (accounts_.back().owner == kOperator) operator_ = &accounts_.back();
        return &accounts_.back();
    }

    void on_event(const Event& e) {
        encode_event(e, names_, match_no_,
                     [this](const std::uint8_t* m, std::size_t len) { publish(m, len); });
        on_private_event(e);
    }

    // Everything the accounts need to know: who has which orders, which command
    // is finished, and the reports. Every kind of event is handled here and only here.
    //
    // Every command ends with exactly one of: Rejected, Rested, Canceled, Reduced,
    // AuctionStarted, Uncrossed, or a Trade that leaves the taker with 0 shares.
    // That is when in_flight goes down.
    void on_private_event(const Event& e) {
        if (e.type == EventType::Trade) return on_trade(e);
        if (LE_UNLIKELY(e.type == EventType::AuctionStarted || e.type == EventType::Uncrossed))
            in_auction_[e.symbol] = e.type == EventType::AuctionStarted;
        Account* a = account_of(e.owner);
        if (LE_UNLIKELY(a == nullptr)) return;
        switch (e.type) {
            case EventType::Accepted: send_report(*a, report_for(e, net::ExecKind::Accepted)); break;
            case EventType::Rejected: {
                net::ExecReport r = report_for(e, net::ExecKind::Rejected);
                r.leaves = 0;
                send_report(*a, r);
                --a->in_flight;
                break;
            }
            case EventType::Rested:
                add_open(*a, e, e.order_id);
                --a->in_flight;
                break;
            case EventType::Canceled:
                send_report(*a, report_for(e, net::ExecKind::Canceled));
                if (e.on_book) forget(*a, e.order_id);
                --a->in_flight;
                break;
            case EventType::Reduced: {  // a Replace that kept id and queue position
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.new_order_id = e.order_id;
                r.last_qty = e.leaves;
                send_report(*a, r);
                if (OpenOrder* o = open_.find(e.order_id)) o->qty = e.leaves;
                --a->in_flight;
                break;
            }
            case EventType::Replaced: {  // Rested or a Trade follows
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.new_order_id = e.other_id;
                send_report(*a, r);
                forget(*a, e.order_id);
                break;
            }
            case EventType::Replenished: {  // nobody's command: an iceberg shows its next part
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.token = 0;  // the event carries the token of whoever traded
                r.new_order_id = e.other_id;
                r.last_qty = e.leaves;
                send_report(*a, r);
                forget(*a, e.order_id);
                add_open(*a, e, e.other_id);
                break;
            }
            case EventType::AuctionStarted:
                send_report(*a, report_for(e, net::ExecKind::AuctionStarted));
                --a->in_flight;
                break;
            case EventType::Uncrossed:
                send_report(*a, report_for(e, net::ExecKind::Uncrossed));
                --a->in_flight;
                break;
            case EventType::Trade: break;  // above
        }
    }
    void on_trade(const Event& e) {
        fill_resting(e, e.owner, e.order_id, e.leaves, e.side);
        // In an auction both orders were resting. Otherwise other_id is the order
        // that just came in, and it is somebody's unfinished command.
        if (LE_UNLIKELY(e.auction != 0))
            return fill_resting(e, e.other_owner, e.other_id, e.other_leaves, opposite(e.side));
        if (Account* taker = account_of(e.other_owner)) {
            net::ExecReport r = report_for(e, net::ExecKind::Fill);
            r.order_id = e.other_id;
            r.side = opposite(e.side);
            r.leaves = e.other_leaves;
            send_report(*taker, r);
            if (e.other_leaves == 0) --taker->in_flight;
        }
    }
    void fill_resting(const Event& e, OwnerId owner, OrderId id, Qty leaves, Side side) {
        Account* a = account_of(owner);
        OpenOrder* o = open_.find(id);
        if (LE_UNLIKELY(a == nullptr)) return;
        // The event's `leaves` is only the visible part of an iceberg. We know the
        // whole, and "0 left" must mean to the client that the order is gone.
        if (LE_LIKELY(o != nullptr)) leaves = o->qty -= e.qty;
        net::ExecReport r = report_for(e, net::ExecKind::Fill);
        r.token = 0;  // the event carries the TAKER's token: not the maker's business
        r.order_id = id;
        r.side = side;
        r.leaves = leaves;
        send_report(*a, r);
        if (leaves == 0) forget(*a, id);
    }
    LE_INLINE void add_open(Account& a, const Event& e, OrderId id) {
        open_.add(a.open, {id, kNil, kNil, e.price, e.leaves, a.owner, e.symbol, e.side, 0});
        // The client hung up while this order was on its way to the book.
        if (LE_UNLIKELY(a.closing)) a.to_cancel.push_back(id);
    }
    LE_INLINE void forget(Account& a, OrderId id) noexcept {
        if (OpenOrder* o = open_.find(id)) open_.remove(a.open, *o);
    }

    static net::ExecReport report_for(const Event& e, net::ExecKind kind) noexcept {
        net::ExecReport r;
        r.kind = kind;
        r.reason = e.reason;
        r.side = e.side;
        r.symbol = e.symbol;
        r.token = e.token;
        r.order_id = e.order_id;
        r.price = e.price;
        r.last_qty = e.qty;
        r.leaves = e.leaves;
        return r;
    }
    LE_INLINE void send_report(Account& a, const net::ExecReport& r) {
        if (LE_LIKELY(a.session != nullptr) && a.session->state == State::Open) send(*a.session, r);
    }
    void send(Session& s, const net::ExecReport& r) {
        ++stats_.reports;
        s.sent = true;
        // A client that does not read fast enough must not make us use endless
        // memory or slow the others down. Cutting it off is the standard answer.
        if (LE_UNLIKELY(!s.out.append(&r, sizeof r))) {
            ++stats_.slow_consumers;
            disconnect(s);
        }
    }
    void flush_sessions() {
        for (Session& s : sessions_)
            if (s.state == State::Open && s.out.size() != 0 && !s.out.drain_to(s.fd)) disconnect(s);
    }

    // ---------------- IO thread: orders in ----------------

    void accept_clients() {
        for (;;) {
            net::Fd fd(::accept4(listener_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!fd) return;
            const auto free = std::find_if(std::begin(sessions_), std::end(sessions_),
                                           [](const Session& s) { return s.state == State::Free; });
            if (free == std::end(sessions_)) {
                ++stats_.refused_sessions;  // fd closes itself: the client sees a hang-up
                continue;
            }
            Session& s = *free;
            const auto slot = static_cast<std::uint32_t>(free - std::begin(sessions_));
            // Buffers are allocated at the login, not for every stranger.
            net::hint_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);
            net::hint_busy_poll(fd);
            net::detect_dead_peer(fd);
            s.fd = std::move(fd);
            s.in.clear();
            s.missed_beats = 0;
            s.state = State::Login;
            watch(s.fd, slot);
            ++stats_.sessions;
        }
    }

    bool serve_session(Session& s, bool readable) {
        std::size_t got = 0;
        const bool alive = !readable || s.in.fill_from(s.fd, got);
        if (got != 0) s.heard = true;
        const std::uint64_t before = stats_.commands;
        if (LE_UNLIKELY(s.state == State::Login)) login(s);
        if (LE_UNLIKELY(s.state == State::Waiting)) open_session(s);
        if (LE_LIKELY(s.state == State::Open)) decode(s);
        // After a hang-up, still process what was sent before it. epoll keeps
        // reporting the closed socket, so we come back here for the rest.
        if (!alive && (s.state == State::Login ||
                       (s.state == State::Open && net::next_frame(s.in) != net::Frame::Ready)))
            disconnect(s);
        return stats_.commands != before;
    }

    LE_COLD void login(Session& s) {
        const net::Frame f = net::next_frame(s.in);
        if (f == net::Frame::NeedMore) return;
        if (f == net::Frame::Garbage) {
            ++stats_.protocol_errors;
            return disconnect(s);
        }
        if (static_cast<net::MsgType>(s.in.data()[0]) != net::MsgType::Login)
            return reject_login(s, 0, net::LoginReject::LoginRequired);
        const auto m = net::take_message<net::LoginMsg>(s.in);
        Account* a = m.account == 0 ? nullptr : account_of(m.account);
        if (cfg_.accounts.empty()) {  // open house
            if (m.account == 0) return reject_login(s, 0, net::LoginReject::BadCredentials);
            if (a == nullptr) a = add_account(m.account, nullptr);
            if (a == nullptr) return reject_login(s, m.account, net::LoginReject::Full);
        } else {
            // Compare with something even if there is no such account. Otherwise a
            // faster "no" would tell which account ids exist.
            static const std::string nobody(net::kMaxSecret, '?');
            const bool known = a != nullptr && a->secret != nullptr;
            const bool same = same_secret(known ? *a->secret : nobody, m.secret, m.secret_len);
            if (!known || !same) return reject_login(s, m.account, net::LoginReject::BadCredentials);
        }
        // Refuse the second one instead of throwing the first one out: two copies
        // of a program that both reconnect would otherwise fight forever.
        if (a->session != nullptr)
            return reject_login(s, m.account, net::LoginReject::AlreadyLoggedIn);
        a->session = &s;
        s.account = a;
        s.keep_orders = m.keep_orders != 0;
        s.state = State::Waiting;
    }
    LE_COLD void reject_login(Session& s, OwnerId account, net::LoginReject why) {
        ++stats_.rejected_logins;
        net::LoginReply r;
        r.type = net::MsgType::LoginRejected;
        r.account = account;
        r.reason = why;
        (void)!::send(s.fd.get(), &r, sizeof r, MSG_NOSIGNAL);
        // Closing with unread input makes TCP send a "reset", which can overtake
        // our answer. So read what is there first.
        std::uint8_t rest[4096];
        for (int i = 0; i < 16 && ::recv(s.fd.get(), rest, sizeof rest, 0) > 0; ++i) {}
        disconnect(s);
    }
    LE_COLD void open_session(Session& s) {
        Account& a = *s.account;
        // Reports about commands of the previous connection would be a riddle to
        // the new one. Wait until they are all through and the list is final.
        if (a.closing || a.in_flight != 0 || !commands_->has_room()) return;
        if (a.keep_orders != s.keep_orders && !cfg_.journal_path.empty()) {
            Command note;  // so that a restarted exchange knows it too
            note.type = kNoteKeepOrders;
            note.owner = a.owner;
            note.ts = ns_since_midnight();
            note.qty = s.keep_orders;
            (void)commands_->try_push(note);
        }
        a.keep_orders = s.keep_orders;
        // Extra room, so that a long list alone cannot count as "reads too slowly".
        s.out = net::ByteBuffer(cfg_.session_output_bytes + sizeof(net::LoginReply) +
                                (a.open.count + std::size_t{1}) * sizeof(net::ExecReport));
        s.rate = TokenBucket(cfg_.messages_per_second, cfg_.message_burst, 1e9 / ns_per_tick());
        s.missed_beats = 0;
        s.state = State::Open;
        ++stats_.logins;
        net::LoginReply hello;
        hello.account = a.id;
        hello.timeout_ms = cfg_.session_timeout_ms;
        hello.open_orders = a.open.count;
        (void)s.out.append(&hello, sizeof hello);
        net::ExecReport r;
        r.kind = net::ExecKind::OrderStatus;
        open_.for_each(a.open, [&](const OpenOrder& o) {
            r.side = o.side;
            r.symbol = o.symbol;
            r.order_id = o.id;
            r.price = o.price;
            r.last_qty = r.leaves = o.qty;
            send(s, r);
        });
        r = {};
        r.kind = net::ExecKind::EndOfStatus;
        send(s, r);
    }

    void decode(Session& s) {
        Account& a = *s.account;
        const std::uint64_t now = ticks();
        // Check for room BEFORE taking a message out. When the queue is full the
        // bytes stay here, then in the kernel, and finally TCP itself slows the
        // sender down. Waiting for room instead could deadlock: the matching
        // thread may itself be waiting for us to empty the event queue.
        for (std::uint32_t n = 0; n < kCommandsPerTurn && commands_->has_room(); ++n) {
            const net::Frame f = net::next_frame(s.in);
            if (f == net::Frame::NeedMore) return;
            if (LE_UNLIKELY(f == net::Frame::Garbage)) {
                ++stats_.protocol_errors;
                return disconnect(s);
            }
            // Over its rate limit: the same trick, just do not read on for now.
            if (LE_UNLIKELY(!s.rate.take(now))) return;
            Command c;
            if (LE_UNLIKELY(!net::take_command(s.in, c))) {
                if (!on_control(s)) {
                    ++stats_.protocol_errors;
                    return disconnect(s);
                }
                if (s.state != State::Open) return;
                continue;
            }
            c.owner = a.owner;  // from the login, never from the message
            c.ts = ns_since_midnight();
            Reason no = Reason::None;
            if (LE_UNLIKELY(a.owner == kOperator)) no = Reason::NotAllowed;  // a referee does not play
            // Count unfinished commands too: each could still become an order.
            else if (LE_UNLIKELY(c.type == CmdType::New &&
                                 a.open.count + a.in_flight >= cfg_.max_open_per_account))
                no = net::kTooManyOrders;
            if (LE_UNLIKELY(no != Reason::None)) {
                refuse(s, c, no);
                if (s.state != State::Open) return;
                continue;
            }
            submit(a, c);
        }
    }
    // Messages that are not orders. False = a client has no business sending this.
    LE_COLD bool on_control(Session& s) {
        const auto type = static_cast<net::MsgType>(s.in.data()[0]);
        if (type == net::MsgType::Heartbeat) {
            (void)net::take_message<net::HeartbeatMsg>(s.in);
            return true;
        }
        if (type != net::MsgType::StartAuction && type != net::MsgType::Uncross) return false;
        const auto m = net::take_message<net::OperatorMsg>(s.in);
        Command c;
        c.type = type == net::MsgType::StartAuction ? CmdType::StartAuction : CmdType::Uncross;
        c.token = m.token;
        c.owner = kOperator;
        c.ts = ns_since_midnight();
        if (s.account->owner != kOperator) {
            refuse(s, c, Reason::NotAllowed);
            return true;
        }
        for (std::size_t i = 0; i < names_.size(); ++i)
            if (std::memcmp(names_[i].data(), m.stock, 8) == 0) {
                c.symbol = static_cast<SymbolId>(i);
                submit(*s.account, c);
                return true;
            }
        refuse(s, c, Reason::BadSymbol);
        return true;
    }
    void refuse(Session& s, const Command& c, Reason why) {
        net::ExecReport r;
        r.kind = net::ExecKind::Rejected;
        r.reason = why;
        r.token = c.token;
        r.order_id = c.order_id;
        r.symbol = c.symbol;
        r.side = c.side;
        r.price = c.price;
        r.last_qty = c.qty;
        send(s, r);
    }
    void submit(Account& a, const Command& c) {
        (void)commands_->try_push(c);  // cannot fail: has_room() was true and we are the only producer
        ++a.in_flight;
        ++stats_.commands;
    }

    // Heartbeats and timeouts, once per beat (a fifth of the timeout). Beats are
    // counted instead of comparing times, so if WE were paused for a minute, the
    // clients do not all look dead at once.
    LE_COLD void beat() {
        last_beat_ = ticks();
        for (Session& s : sessions_) {
            if (s.state == State::Free) continue;
            // A stranger must log in in time, whatever else it sends.
            const bool stranger = s.state == State::Login;
            // A complete message that waits here for its rate limit: the silence is our doing.
            const bool held_back = s.state == State::Open && net::next_frame(s.in) == net::Frame::Ready;
            s.missed_beats = !stranger && (s.heard || held_back) ? 0 : s.missed_beats + 1;
            s.heard = false;
            if (s.missed_beats >= net::kMissedBeats) {
                ++stats_.timeouts;
                disconnect(s);
                continue;
            }
            if (s.state == State::Open && !s.sent) {
                const net::HeartbeatMsg m;
                (void)s.out.append(&m, sizeof m);  // full: then it has enough to read
            }
            s.sent = false;
        }
    }

    // Cancel-on-disconnect, unless the client asked to keep its orders: nobody is
    // watching them any more. The IO thread knows the ids, so the matching thread
    // sees only ordinary cancels and is never stuck in one long "cancel everything".
    void disconnect(Session& s) {
        Account* a = s.account;
        const bool was_open = s.state == State::Open;
        s.fd.reset();  // also removes it from epoll
        s.in.clear();
        s.out = net::ByteBuffer(0);
        s.account = nullptr;
        s.state = State::Free;
        if (a == nullptr) return;
        a->session = nullptr;
        if (!was_open || a->keep_orders) return;
        a->closing = true;
        closing_.push_back(a);
        open_.for_each(a->open, [&](const OpenOrder& o) { a->to_cancel.push_back(o.id); });
    }
    LE_COLD bool cancel_for_closing() {
        bool busy = false;
        for (std::size_t i = 0; i < closing_.size();) {
            Account& a = *closing_[i];
            for (std::uint32_t n = 0;
                 n < kCommandsPerTurn && !a.to_cancel.empty() && commands_->has_room(); ++n) {
                Command c;
                c.type = CmdType::Cancel;
                c.order_id = a.to_cancel.back();
                c.owner = a.owner;
                c.ts = ns_since_midnight();
                a.to_cancel.pop_back();
                submit(a, c);  // if it filled in the meantime the engine rejects this: fine
                busy = true;
            }
            if (a.to_cancel.empty() && a.in_flight == 0) {
                a.closing = false;
                closing_[i] = closing_.back();
                closing_.pop_back();
            } else {
                ++i;
            }
        }
        return busy;
    }

    ExchangeConfig cfg_;
    std::vector<Stock8> names_;

    // Matching thread only. Aligned so the two threads never share a cache line.
    alignas(kNoShare) MatchingEngine engine_;
    std::optional<JournalWriter> journal_;
    std::vector<Event> backlog_;
    std::size_t backlog_sent_ = 0;
    bool journal_full_ = false;
    Histogram match_latency_;

    alignas(kNoShare) std::unique_ptr<SpscQueue<Command, kQueue>> commands_;  // IO -> matching
    std::unique_ptr<SpscQueue<Event, kQueue>> events_;                        // matching -> IO

    // IO thread only.
    alignas(kNoShare) net::MoldHistory history_;
    net::MoldSession mold_session_;
    net::MoldPacketizer packetizer_;
    net::Fd feed_a_, feed_b_, retransmit_, listener_, epoll_;
    Session sessions_[kMaxSessions];
    std::vector<Account> accounts_;
    IdMap account_index_{kMaxAccounts};  // account id -> position in accounts_, plus 1
    Account* operator_ = nullptr;
    std::vector<Account*> closing_;
    OpenOrders open_;
    std::vector<bool> in_auction_;       // by symbol
    Recovery recovery_;
    IoStats stats_;
    std::uint64_t match_no_ = 0;
    std::uint64_t last_packet_ = 0, heartbeat_ticks_ = 0;
    std::uint64_t last_beat_ = 0, beat_ticks_ = 0;
    bool feed_flushed_ = true;
    std::uint32_t first_session_ = 0;

    alignas(kNoShare) std::atomic<bool> stop_io_{false};
    std::atomic<bool> stop_match_{false}, match_done_{false};
    std::thread io_thread_, match_thread_;
};

}  // namespace le
