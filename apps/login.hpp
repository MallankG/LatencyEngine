#pragma once
// How the client programs find their account and log in.
#include <stdexcept>
#include <thread>

#include "app.hpp"
#include "le/exchange/accounts.hpp"
#include "le/net/order_entry.hpp"

namespace app {

// Secrets come from a file, never from the command line: everybody on the machine
// can read command lines with `ps`. The format is that of the exchange's file; a
// client's own copy should contain only its own line.
inline le::net::Credentials find_login(const std::string& accounts_file, le::OwnerId id,
                                       bool keep_orders = false) {
    if (accounts_file.empty()) return {id, le::net::kDemoSecret, keep_orders};
    for (const le::AccountConfig& a : le::load_accounts(accounts_file))
        if (a.id == id) return {id, a.secret, keep_orders};
    throw std::runtime_error("no account " + std::to_string(id) + " in " + accounts_file);
}

// Polls until the login is through. Throws if it is refused or takes too long.
template <class F>
void finish_login(le::net::OrderClient& client, F&& on_report) {
    const std::uint64_t end = le::mono_ns() + 5'000'000'000;
    while (!client.ready()) {
        client.poll(on_report);
        if (!client.connected() && !client.ready())
            throw std::runtime_error(std::string("login failed: ") + client.why_disconnected());
        if (le::mono_ns() > end) throw std::runtime_error("login failed: no answer");
        std::this_thread::yield();
    }
}

}  // namespace app
