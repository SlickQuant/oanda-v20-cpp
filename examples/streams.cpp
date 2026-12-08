#include <cstdlib>
#include <iostream>
#include <mutex>
#include <oanda/v20/stream.hpp>
using namespace oanda::v20;
// Both streams call back on a shared thread pool, so each line is written whole under one lock.
void print_line(std::ostream& out, std::string line) {
    static std::mutex mutex;
    line += '\n';
    std::lock_guard lock(mutex);
    out << line;
}
int main() {
    const auto token = std::getenv("OANDA_TOKEN"), account = std::getenv("OANDA_ACCOUNT_ID");
    if (!token || !account) {
        std::cerr << "Set OANDA_TOKEN and OANDA_ACCOUNT_ID for Practice.\n";
        return 1;
    }
    client_config config;
    config.token_ = token;
    stream_callbacks callbacks;
    callbacks.error_ = [](const error& e) {
        print_line(std::cerr, e.message_);
    };
    auto print_event = [](const auto& event) {
        std::visit(
            [](const auto& e) {
                print_line(std::cout, json(e).dump());
            },
            event);
    };
    auto pricing =
        stream::pricing(config, {.account_id_ = account, .instruments_ = {"EUR_USD"}}, print_event, callbacks);
    auto transactions = stream::transactions(config, {.account_id_ = account}, print_event, callbacks);
    pricing->open();
    transactions->open();
    print_line(std::cout, "Press Enter to close streams.");
    std::cin.get();
    pricing->close();
    transactions->close();
}
