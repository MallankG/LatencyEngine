#pragma once
// What every program here needs: --name=value options, --help, and Ctrl-C.
#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

namespace app {

// Set by Ctrl-C or `kill`. Main loops check it. A signal handler may do almost
// nothing safely; storing into a lock-free atomic is allowed.
inline std::atomic<bool> g_stop{false};
inline void stop_on_signals() {
    struct sigaction sa {};
    sa.sa_handler = [](int) { g_stop.store(true, std::memory_order_relaxed); };
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
}
inline bool stopping() { return g_stop.load(std::memory_order_relaxed); }

// Ask for each option once, then call done(): it prints --help, or complains
// about options nobody asked for (a typo must not silently mean "default").
class Args {
public:
    Args(int argc, char** argv, const char* about) : about_(about), program_(argv[0]) {
        for (int i = 1; i < argc; ++i) given_.push_back({argv[i], false});
    }
    std::string str(const char* name, const std::string& fallback, const char* help) {
        help_ += "  --" + std::string(name) + "=" + fallback + "\n        " + help + "\n";
        const std::string prefix = "--" + std::string(name) + "=";
        std::string v = fallback;
        for (auto& g : given_)
            if (g.text.starts_with(prefix)) {
                v = g.text.substr(prefix.size());
                g.used = true;
            }
        return v;
    }
    template <class T>
    T num(const char* name, T fallback, const char* help) {
        char def[64];
        const auto w = std::to_chars(def, def + sizeof def, fallback);
        const std::string text = str(name, std::string(def, w.ptr), help);
        T v{};
        const char* end = text.data() + text.size();
        const auto r = std::from_chars(text.data(), end, v);
        if (r.ec != std::errc{} || r.ptr != end) fail("bad number for --" + std::string(name));
        return v;
    }
    // The next word that is not an option, or "" if there is none.
    std::string word() {
        for (auto& g : given_)
            if (!g.used && !g.text.starts_with("-")) {
                g.used = true;
                return g.text;
            }
        return "";
    }
    void done() const {
        for (const auto& g : given_)
            if (g.text == "--help" || g.text == "-h") {
                std::printf("%s\n\nusage: %s [--option=value ...]   (defaults shown)\n%s", about_,
                            program_, help_.c_str());
                std::exit(0);
            }
        for (const auto& g : given_)
            if (!g.used) fail("unknown option '" + g.text + "' (options look like --name=value)");
    }
    [[noreturn]] void fail(const std::string& why) const {
        std::fprintf(stderr, "%s: %s\nTry --help.\n", program_, why.c_str());
        std::exit(2);
    }

private:
    struct Given {
        std::string text;
        bool used;
    };
    const char* about_;
    const char* program_;
    std::vector<Given> given_;
    std::string help_;
};

inline std::vector<std::string> split(std::string_view s, char by) {
    std::vector<std::string> out;
    while (!s.empty()) {
        const auto cut = std::min(s.find(by), s.size());
        out.emplace_back(s.substr(0, cut));
        s.remove_prefix(std::min(cut + 1, s.size()));
    }
    return out;
}

// "AAPL,MSFT,..." padded with made-up names when more are wanted.
inline std::vector<std::string> make_symbols(std::size_t n) {
    std::vector<std::string> v{"AAPL", "MSFT", "NVDA", "AMZN"};
    v.resize(std::min(n, v.size()));
    while (v.size() < n) v.push_back("SYM" + std::to_string(v.size()));
    return v;
}

inline unsigned long long ull(std::uint64_t v) { return v; }  // for printf

// Turns an exception from setup code into a one-line message and exit code 1.
template <class F>
int run(F&& body) {
    try {
        return body();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}

}  // namespace app
