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
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"
#include "le/common/thread.hpp"
#include "le/concurrent/spsc_queue.hpp"
#include "le/exchange/itch_encode.hpp"
#include "le/exchange/journal.hpp"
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
    std::uint32_t max_orders = 1U << 20;
    std::uint32_t max_open_per_session = 16'384;
    std::size_t session_output_bytes = 1 << 20;  // slower clients than this get cut off
    std::size_t history_messages = 1 << 20;      // power of two, 64 bytes each
    std::string journal_path;                    // empty = no journal
    // Commands, 48 bytes each. The last max_orders of them are kept for cancels.
    std::uint64_t journal_capacity = 1U << 22;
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
          epoll_(epoll_create1(EPOLL_CLOEXEC)) {
        if (!epoll_) net::throw_errno("epoll_create1");
        if (!cfg.journal_path.empty() && cfg.journal_capacity <= cfg.max_orders)
            throw std::invalid_argument("journal capacity must be larger than max orders");
        if (!cfg.journal_path.empty())
            journal_.emplace(cfg.journal_path, cfg.symbols.size(), cfg.max_orders,
                             cfg.journal_capacity);
        backlog_.reserve(4096);
        watch(listener_, kListenerKey);
        watch(retransmit_, kRetransmitKey);
        heartbeat_ticks_ =
            static_cast<std::uint64_t>(static_cast<double>(cfg.heartbeat_ns) / ns_per_tick());

        // First messages of the day. Anyone who joins later asks for them again.
        std::uint8_t m[itch::kMaxMessage];
        const std::uint64_t ts = ns_since_midnight();
        publish(m, itch::encode_system(m, 'O', ts));
        for (std::size_t s = 0; s < names_.size(); ++s)
            publish(m, itch::encode_directory(m, locate_of(static_cast<SymbolId>(s)),
                                              names_[s].data(), ts));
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
            if (s.state == State::Open && (readable[slot] || s.in.size() != 0))
                busy |= serve_session(s, readable[slot]);
            if (s.state == State::Closing) busy |= finish_closing(s);
        }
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
            if (LE_LIKELY(journal_->remaining() > cfg_.max_orders)) (void)journal_->append(c);
            else if (c.type == CmdType::Cancel) record_late = true;
            else return refuse_unjournaled(c);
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
    std::uint32_t busy_sessions() const noexcept {
        std::uint32_t n = 0;
        for (const Session& s : sessions_) n += s.state != State::Free;
        return n;
    }

private:
    static constexpr std::uint32_t kListenerKey = 1000, kRetransmitKey = 1001;
    static constexpr std::uint32_t kCommandsPerTurn = 256;   // per session and io_poll
    static constexpr std::size_t kEventsPerPoll = 1024;  // then give input a turn

    // Closing: the client is gone but its orders are still being cancelled.
    // The slot is reused only after the last of its events has come back.
    enum class State : std::uint8_t { Free, Open, Closing };
    struct Session {
        State state = State::Free;
        std::uint32_t generation = 0;
        OwnerId owner = 0;
        net::Fd fd;
        net::ByteBuffer in{1 << 14};
        net::ByteBuffer out{0};
        std::optional<IdMap> resting;       // ids of this client's orders in the book
        std::uint64_t in_flight = 0;        // commands sent to the engine, not finished yet
        std::vector<OrderId> to_cancel;     // Closing: cancels still to be queued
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

    // An owner id is (generation << 4 | session slot): finding the session is an
    // array access, and the generation makes ids of earlier clients not match.
    Session* session_of(OwnerId owner) noexcept {
        Session& s = sessions_[owner % kMaxSessions];
        return s.owner == owner && s.state != State::Free ? &s : nullptr;
    }

    void on_event(const Event& e) {
        std::uint8_t m[itch::kMaxMessage];
        if (const std::size_t len = encode_event(m, e, names_, match_no_)) publish(m, len);

        if (e.type == EventType::Trade) {
            if (Session* maker = session_of(e.owner)) {
                net::ExecReport r = report_for(e, net::ExecKind::Fill);
                r.token = 0;  // the event carries the TAKER's token: not the maker's business
                send_report(*maker, r);
                if (e.leaves == 0) maker->resting->take(e.order_id);
            }
            if (Session* taker = session_of(e.other_owner)) {
                net::ExecReport r = report_for(e, net::ExecKind::Fill);
                r.order_id = e.other_id;
                r.side = opposite(e.side);
                r.leaves = e.other_leaves;
                send_report(*taker, r);
                if (e.other_leaves == 0) --taker->in_flight;
            }
            return;
        }

        Session* s = session_of(e.owner);
        if (LE_UNLIKELY(s == nullptr)) return;
        // Every command ends with exactly one of: Rejected, Rested, Canceled,
        // Reduced, or a Trade that leaves the taker with 0 shares. That is when
        // in_flight goes down.
        switch (e.type) {
            case EventType::Accepted: send_report(*s, report_for(e, net::ExecKind::Accepted)); break;
            case EventType::Rejected: {
                net::ExecReport r = report_for(e, net::ExecKind::Rejected);
                r.leaves = 0;
                send_report(*s, r);
                --s->in_flight;
                break;
            }
            case EventType::Rested:
                s->resting->insert(e.order_id, 1);
                // The client hung up while this order was on its way to the book.
                if (LE_UNLIKELY(s->state == State::Closing)) s->to_cancel.push_back(e.order_id);
                --s->in_flight;
                break;
            case EventType::Canceled: {
                net::ExecReport r = report_for(e, net::ExecKind::Canceled);
                send_report(*s, r);
                if (e.on_book) s->resting->take(e.order_id);
                --s->in_flight;
                break;
            }
            case EventType::Reduced: {  // a Replace that kept id and queue position
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.new_order_id = e.order_id;
                r.last_qty = e.leaves;
                send_report(*s, r);
                --s->in_flight;
                break;
            }
            case EventType::Replaced: {
                net::ExecReport r = report_for(e, net::ExecKind::Replaced);
                r.new_order_id = e.other_id;
                send_report(*s, r);
                s->resting->take(e.order_id);
                break;
            }
            default: break;
        }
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
    void send_report(Session& s, const net::ExecReport& r) {
        if (s.state != State::Open) return;
        ++stats_.reports;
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
            net::hint_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);
            net::hint_busy_poll(fd);
            net::detect_dead_peer(fd);
            s.fd = std::move(fd);
            s.owner = ++s.generation * kMaxSessions + slot;
            s.in.clear();
            s.out = net::ByteBuffer(cfg_.session_output_bytes);
            s.resting.emplace(cfg_.max_open_per_session);
            s.in_flight = 0;
            s.to_cancel.clear();
            s.state = State::Open;
            watch(s.fd, slot);
            ++stats_.sessions;
        }
    }

    bool serve_session(Session& s, bool readable) {
        std::size_t got = 0;
        const bool alive = !readable || s.in.fill_from(s.fd, got);
        const std::uint64_t before = stats_.commands;
        decode(s);
        // After a hang-up, still process what was sent before it. epoll keeps
        // reporting the closed socket, so we come back here for the rest.
        if (!alive && s.state == State::Open && net::next_frame(s.in) != net::Frame::Ready)
            disconnect(s);
        return stats_.commands != before;
    }

    void decode(Session& s) {
        // Check for room BEFORE taking a message out. When the queue is full the
        // bytes stay here, then in the kernel, and finally TCP itself slows the
        // sender down. Waiting for room instead could deadlock: the matching
        // thread may itself be waiting for us to empty the event queue.
        for (std::uint32_t n = 0; n < kCommandsPerTurn && commands_->has_room(); ++n) {
            const net::Frame f = net::next_frame(s.in);
            if (f == net::Frame::NeedMore) return;
            Command c;
            if (LE_UNLIKELY(f == net::Frame::Garbage || !net::take_command(s.in, c))) {
                ++stats_.protocol_errors;
                return disconnect(s);
            }
            c.owner = s.owner;  // from the connection, never from the message
            c.ts = ns_since_midnight();
            // Count unfinished commands too: each could still become an order.
            // This also guarantees that `resting` can never overflow.
            if (LE_UNLIKELY(c.type == CmdType::New &&
                            s.resting->size() + s.in_flight >= cfg_.max_open_per_session)) {
                refuse(s, c, net::kTooManyOrders);
                if (s.state != State::Open) return;
                continue;
            }
            submit(s, c);
        }
    }
    void refuse(Session& s, const Command& c, Reason why) {
        net::ExecReport r;
        r.kind = net::ExecKind::Rejected;
        r.reason = why;
        r.token = c.token;
        r.symbol = c.symbol;
        r.side = c.side;
        r.price = c.price;
        r.last_qty = c.qty;
        send_report(s, r);
    }
    void submit(Session& s, const Command& c) {
        (void)commands_->try_push(c);  // cannot fail: has_room() was true and we are the only producer
        ++s.in_flight;
        ++stats_.commands;
    }

    // Cancel-on-disconnect: nobody is watching these orders any more. The IO
    // thread knows the ids, so the matching thread sees only ordinary cancels
    // and is never stuck in one long "cancel everything" job.
    void disconnect(Session& s) {
        s.fd.reset();  // also removes it from epoll
        s.in.clear();
        s.out = net::ByteBuffer(0);
        s.state = State::Closing;
        s.resting->for_each_key([&](OrderId id) { s.to_cancel.push_back(id); });
    }
    bool finish_closing(Session& s) {
        bool busy = false;
        for (std::uint32_t n = 0;
             n < kCommandsPerTurn && !s.to_cancel.empty() && commands_->has_room(); ++n) {
            Command c;
            c.type = CmdType::Cancel;
            c.order_id = s.to_cancel.back();
            c.owner = s.owner;
            c.ts = ns_since_midnight();
            s.to_cancel.pop_back();
            submit(s, c);  // if it filled in the meantime the engine rejects this: fine
            busy = true;
        }
        if (s.to_cancel.empty() && s.in_flight == 0) {
            s.state = State::Free;
            s.resting.reset();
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
    IoStats stats_;
    std::uint64_t match_no_ = 0;
    std::uint64_t last_packet_ = 0, heartbeat_ticks_ = 0;
    bool feed_flushed_ = true;
    std::uint32_t first_session_ = 0;

    alignas(kNoShare) std::atomic<bool> stop_io_{false};
    std::atomic<bool> stop_match_{false}, match_done_{false};
    std::thread io_thread_, match_thread_;
};

}  // namespace le
