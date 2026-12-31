#pragma once
// What a client must remember to survive a change of leader: its requests that may
// not have arrived, and how many reports it has seen. No sockets in here, so the
// simulated cluster tests the same code that real clients use.
#include <deque>
#include <optional>

#include "le/net/order_entry.hpp"

namespace le::cluster {

class ClientSession {
public:
    struct Request {
        std::uint32_t number;
        std::uint8_t len;
        std::uint8_t bytes[32];
    };
    // More unanswered requests than this: something is badly wrong, stop sending.
    static constexpr std::size_t kMaxWaiting = 1 << 16;

    bool started() const noexcept { return started_; }  // was logged in at least once
    std::uint32_t last_report() const noexcept { return last_report_; }
    std::size_t waiting() const noexcept { return waiting_.size(); }
    std::uint32_t last_request() const noexcept { return last_request_; }

    net::ClusterLoginMsg login(const net::Credentials& who) const {
        if (who.secret.size() < net::kMinSecret || who.secret.size() > net::kMaxSecret)
            throw std::invalid_argument("a secret must have 16 to 32 characters");
        net::ClusterLoginMsg m;
        m.account = who.account;
        m.keep_orders = who.keep_orders;
        m.secret_len = static_cast<std::uint8_t>(who.secret.size());
        std::memcpy(m.secret, who.secret.data(), who.secret.size());
        m.resume = started_;
        m.last_report = last_report_;
        return m;
    }

    // Numbers a request and keeps a copy until it is agreed. Null = cannot take it.
    template <class T>
    const Request* add(T m) {
        static_assert(sizeof m <= sizeof(Request::bytes));
        if (!started_ || waiting_.size() == kMaxWaiting) return nullptr;
        m.request = ++last_request_;
        Request& r = waiting_.emplace_back();
        r.number = m.request;
        r.len = sizeof m;
        std::memcpy(r.bytes, &m, sizeof m);
        return &r;
    }

    // Accepted. Calls send_again(const Request&) for what the cluster does not have.
    template <class F>
    void on_login(const net::ClusterLoginReply& r, F&& send_again) {
        if (!started_) {  // a new program goes on counting where the last one stopped
            started_ = true;
            last_request_ = r.last_request;
            last_report_ = r.last_report;
        }
        agreed(r.last_request);
        for (const Request& w : waiting_) send_again(w);
    }
    void agreed(std::uint32_t up_to) noexcept {
        while (!waiting_.empty() && waiting_.front().number <= up_to) waiting_.pop_front();
    }

    enum class Verdict { Deliver, Seen, Hole };
    Verdict on_report(const net::ExecReport& r) noexcept {
        if (r.number == 0) return Verdict::Deliver;  // order status, not part of the story
        if (r.number <= last_report_) return Verdict::Seen;
        if (r.number != last_report_ + 1) return Verdict::Hole;
        last_report_ = r.number;
        return Verdict::Deliver;
    }

    // Works through everything the exchange has sent. `events` provides
    //   send_again(const Request&), on_login(const ClusterLoginReply&),
    //   on_refused(const ClusterLoginReply&), on_report(const ExecReport&)
    // False = hang up and try again, maybe elsewhere.
    template <class Events>
    bool read(net::ByteBuffer& in, Events&& events) {
        net::Frame f;
        while ((f = net::next_frame(in)) == net::Frame::Ready) {
            switch (static_cast<net::MsgType>(in.data()[0])) {
                case net::MsgType::Exec: {
                    const auto r = net::take_message<net::ExecReport>(in);
                    const Verdict v = on_report(r);
                    if (v == Verdict::Hole) return false;  // the login will fetch what is missing
                    if (v == Verdict::Deliver) events.on_report(r);
                    break;
                }
                case net::MsgType::Heartbeat:
                    agreed(net::take_message<net::HeartbeatMsg>(in).request);
                    break;
                case net::MsgType::ClusterLoginReply: {
                    const auto r = net::take_message<net::ClusterLoginReply>(in);
                    if (r.reason != net::LoginReject::None) {
                        events.on_refused(r);
                        return false;
                    }
                    events.on_login(r);
                    on_login(r, [&](const Request& w) { events.send_again(w); });
                    break;
                }
                default: return false;
            }
        }
        return f != net::Frame::Garbage;
    }

private:
    std::deque<Request> waiting_;
    std::uint32_t last_request_ = 0, last_report_ = 0;
    bool started_ = false;
};

}  // namespace le::cluster
