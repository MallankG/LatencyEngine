#pragma once
// Who may log in. Read once at startup from a text file:
//
//   # id  name   secret                       (optional) role
//   1     maker  9f3c5a1be07d42688e11
//   9     floor  5bd0c7721f6e4a03b9ce         operator
//
// The secrets are stored as they are, so the file must be readable only by its
// owner (chmod 600). Never print one: error messages name the line instead.
#include <array>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "le/net/order_entry.hpp"

namespace le {

struct AccountConfig {
    OwnerId id = 0;  // owner of the account's orders. The same after every restart
    std::string name;
    std::string secret;
    bool is_operator = false;  // may start auctions, but may not trade
};

inline void check_accounts(const std::vector<AccountConfig>& accounts) {
    int operators = 0;
    for (std::size_t i = 0; i < accounts.size(); ++i) {
        const AccountConfig& a = accounts[i];
        const auto fail = [&](const char* why) {
            throw std::invalid_argument("account " + std::to_string(a.id) + ": " + why);
        };
        if (a.id == kOperator) fail("id 0 is reserved");
        if (a.secret.size() < net::kMinSecret || a.secret.size() > net::kMaxSecret)
            fail("the secret must have 16 to 32 characters");
        for (std::size_t j = 0; j < i; ++j)
            if (accounts[j].id == a.id) fail("listed twice");
        // Both would act as the same owner, and replies could not be told apart.
        if (a.is_operator && ++operators > 1) fail("only one account can be the operator");
    }
}

inline std::vector<AccountConfig> load_accounts(const std::string& path) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("cannot open accounts file " + path);
    std::vector<AccountConfig> out;
    std::string line;
    for (int no = 1; std::getline(file, line); ++no) {
        std::istringstream words(line.substr(0, line.find('#')));
        std::string id, role, extra;
        AccountConfig a;
        if (!(words >> id)) continue;  // empty line or comment
        const char* end = id.data() + id.size();
        const auto r = std::from_chars(id.data(), end, a.id);
        const bool ok = r.ec == std::errc{} && r.ptr == end && (words >> a.name >> a.secret) &&
                        (!(words >> role) || role == "operator") && !(words >> extra);
        if (!ok)
            throw std::runtime_error(path + " line " + std::to_string(no) +
                                     ": expected 'id name secret [operator]'");
        a.is_operator = !role.empty();
        out.push_back(std::move(a));
    }
    check_accounts(out);
    return out;
}

// memcmp stops at the first wrong byte, so its running time tells an attacker
// how much of a guess was right, and the secret can be guessed byte by byte.
// Here every byte is always looked at, and only the total is judged.
inline bool same_secret(const std::string& right, const char* given, std::size_t given_len) noexcept {
    std::array<char, net::kMaxSecret> a{}, b{};
    std::memcpy(a.data(), right.data(), std::min(right.size(), a.size()));
    std::memcpy(b.data(), given, std::min(given_len, b.size()));
    // volatile: the compiler must not notice that it could stop early.
    volatile std::size_t diff = right.size() ^ given_len;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff = diff | static_cast<std::size_t>(static_cast<unsigned char>(a[i] ^ b[i]));
    return diff == 0;
}

}  // namespace le
