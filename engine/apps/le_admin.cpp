// The market operator's tool: starts and ends auctions.
//
//   le_admin auction-start AAPL --account=9 --accounts=operator.txt
//   le_admin uncross AAPL       --account=9 --accounts=operator.txt
#include <optional>

#include "login.hpp"
#include "le/exchange/itch_encode.hpp"

int main(int argc, char** argv) {
    return app::run([&] {
        app::Args args(argc, argv, "Market operator: le_admin auction-start|uncross SYMBOL [options]");
        const auto exchange = app::parse_endpoints(
            args.str("tcp", "127.0.0.1:31000", "exchange order entry; of a cluster: all copies, with commas"));
        const auto account = args.num("account", le::OwnerId{9}, "account id, must be the operator's");
        const std::string accounts = args.str("accounts", "", "file with the line of that account");
        const std::string what = args.word(), symbol = args.word();
        args.done();
        if ((what != "auction-start" && what != "uncross") || symbol.empty())
            args.fail("expected: auction-start SYMBOL or uncross SYMBOL");
        const auto stock = le::pad_ticker(symbol);

        return app::with_client(exchange, [&]<class Client>(const typename Client::Address& at) {
            Client client(at, app::find_login(accounts, account));
            app::finish_login(client, [](const le::net::ExecReport&) {});
            client.send_operator(what == "uncross" ? le::net::MsgType::Uncross
                                                   : le::net::MsgType::StartAuction,
                                 1, stock);
            std::optional<le::net::ExecReport> answer;
            const std::uint64_t end = le::mono_ns() + 5'000'000'000;
            while (!answer && client.connected() && le::mono_ns() < end) {
                client.poll([&](const le::net::ExecReport& r) { answer = r; });
                std::this_thread::yield();
            }
            if (!answer) throw std::runtime_error("no answer from the exchange");
            switch (answer->kind) {
                case le::net::ExecKind::AuctionStarted:
                    std::printf("%s: auction started\n", symbol.c_str());
                    return 0;
                case le::net::ExecKind::Uncrossed:
                    std::printf("%s: %u shares traded at $%.2f\n", symbol.c_str(), answer->last_qty,
                                answer->price / 10'000.0);
                    return 0;
                default:
                    std::fprintf(stderr, "%s: refused: %s\n", symbol.c_str(),
                                 le::net::reason_name(answer->reason));
                    return 1;
            }
        });
    });
}
