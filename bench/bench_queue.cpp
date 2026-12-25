// How much do the tricks in SpscQueue buy, compared with simpler queues?
// Usage: bench_queue [producer_cpu=1] [consumer_cpu=2]
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

#include "bench_util.hpp"
#include "le/concurrent/spsc_queue.hpp"
#include "le/match/messages.hpp"

namespace {
using namespace le;
constexpr std::size_t kCap = 4096;

// Correct, but does three things "wrong": both indices share a cache line, all
// operations are seq_cst, and every call reads the other thread's index.
template <class T>
class NaiveSpsc {
public:
    bool try_push(const T& v) {
        const std::size_t t = tail_;
        if (t - head_ == kCap) return false;
        slots_[t % kCap] = v;
        tail_ = t + 1;
        return true;
    }
    bool try_pop(T& out) {
        const std::size_t h = head_;
        if (h == tail_) return false;
        out = slots_[h % kCap];
        head_ = h + 1;
        return true;
    }

private:
    alignas(64) std::atomic<std::size_t> tail_{0};
    std::atomic<std::size_t> head_{0};
    alignas(64) T slots_[kCap];
};

template <class T>
class MutexQueue {
public:
    bool try_push(const T& v) {
        const std::lock_guard lock(m_);
        if (q_.size() == kCap) return false;
        q_.push_back(v);
        return true;
    }
    bool try_pop(T& out) {
        const std::lock_guard lock(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop_front();
        return true;
    }

private:
    std::mutex m_;
    std::deque<T> q_;
};

std::uint64_t& stamp(std::uint64_t& v) { return v; }
std::uint64_t& stamp(Event& e) { return e.token; }

template <class Q, class T>
void push(Q& q, const T& v) { while (!q.try_push(v)) cpu_relax(); }
template <class Q, class T>
void pop(Q& q, T& v) { while (!q.try_pop(v)) cpu_relax(); }

// Producer sends 0..n-1 as fast as it can. The consumer checks order.
template <class Q, class T>
void throughput(bench::Runs& runs, std::size_t n, int cpu_a, int cpu_b) {
    const auto q = std::make_unique<Q>();
    std::atomic<bool> ready{false}, ok{true};
    std::thread consumer([&] {
        pin_this_thread(cpu_b);
        ready = true;
        T v{};
        bool good = true;
        for (std::size_t i = 0; i < n; ++i) {
            pop(*q, v);
            good &= stamp(v) == i;
        }
        ok = good;
    });
    pin_this_thread(cpu_a);
    while (!ready) cpu_relax();
    const auto t0 = ticks_begin();
    T v{};
    for (std::size_t i = 0; i < n; ++i) {
        stamp(v) = i;
        push(*q, v);
    }
    consumer.join();
    runs.add(ticks_end() - t0, n);
    bench::require(ok, "queue delivered every item in order");
}

// A sends one item, B sends it back. Half of this is a one-way hand-off.
template <class Q>
void ping_pong(Histogram& h, std::size_t n, int cpu_a, int cpu_b) {
    const auto there = std::make_unique<Q>(), back = std::make_unique<Q>();
    const std::size_t warm = n / 10;
    std::thread echo([&] {
        pin_this_thread(cpu_b);
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < n + warm; ++i) {
            pop(*there, v);
            push(*back, v);
        }
    });
    pin_this_thread(cpu_a);
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < n + warm; ++i) {
        const auto t0 = ticks_begin();
        push(*there, i);
        pop(*back, v);
        const auto t1 = ticks_end();
        if (i >= warm) h.record(t1 - t0);
        bench::require(v == i, "echo returned the same item");
    }
    echo.join();
}

template <class T>
void throughput_table(const char* what, std::size_t n, int a, int b) {
    bench::Runs fast, naive, mutex;
    for (int r = 0; r < 7; ++r) {  // interleaved, so noise hits all three alike
        throughput<SpscQueue<T, kCap>, T>(fast, n, a, b);
        throughput<NaiveSpsc<T>, T>(naive, n, a, b);
        throughput<MutexQueue<T>, T>(mutex, n / 4, a, b);
    }
    std::printf("payload %zu bytes (%s), 7 runs\n", sizeof(T), what);
    bench::Runs::print_header();
    fast.print_row("SpscQueue");
    naive.print_row("naive SPSC");
    mutex.print_row("mutex + deque");
    std::printf("\n");
}
}  // namespace

int main(int argc, char** argv) {
    const int a = bench::arg_int(argc, argv, 1, 1), b = bench::arg_int(argc, argv, 2, 2);
    bench::print_env("bench_queue", a);
    std::printf("second thread on cpu %d, capacity %zu\n\n", b, kCap);
    throughput_table<std::uint64_t>("one integer", 10'000'000, a, b);
    throughput_table<Event>("a matching-engine Event", 5'000'000, a, b);

    const auto fast = std::make_unique<Histogram>(), naive = std::make_unique<Histogram>(),
               mutex = std::make_unique<Histogram>();
    for (int r = 0; r < 5; ++r) {
        ping_pong<SpscQueue<std::uint64_t, kCap>>(*fast, 200'000, a, b);
        ping_pong<NaiveSpsc<std::uint64_t>>(*naive, 200'000, a, b);
        ping_pong<MutexQueue<std::uint64_t>>(*mutex, 200'000, a, b);
    }
    std::printf("ping-pong round trip = two hand-offs\n");
    Histogram::print_header();
    fast->print_row("SpscQueue", ns_per_tick());
    naive->print_row("naive SPSC", ns_per_tick());
    mutex->print_row("mutex + deque", ns_per_tick());
}
