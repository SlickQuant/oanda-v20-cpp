#include <boost/asio.hpp>
#include <cstdlib>
#include <future>
#include <iostream>
#include <oanda/v20/client.hpp>
using namespace oanda::v20;
int main() {
    const char* token = std::getenv("OANDA_TOKEN");
    if (!token) {
        std::cerr << "Set OANDA_TOKEN for your Practice account.\n";
        return 1;
    }
    client_config config;
    config.token_ = token;
    client sdk(config);
    auto accounts = sdk.list_accounts();
    if (!accounts) {
        std::cerr << accounts.error().message_ << '\n';
        return 1;
    }
    std::cout << json(accounts.value().body_).dump(2) << '\n';
    std::promise<void> done;
    auto finished = done.get_future();
    sdk.async_list_accounts({}, [&](auto response) {
        std::cout << "Callback succeeded: " << bool(response) << '\n';
        done.set_value();
    });
    finished.get();
    boost::asio::io_context io;
    auto future = boost::asio::co_spawn(io, sdk.co_list_accounts(), boost::asio::use_future);
    io.run();
    std::cout << "Coroutine succeeded: " << bool(future.get()) << '\n';
    // Tracking account snapshots and incremental updates is left to the application.
    if (accounts.value().body_.accounts_ && !accounts.value().body_.accounts_->empty()) {
        auto id = accounts.value().body_.accounts_->front().id_;
        if (id) {
            auto snapshot = sdk.get_account({.account_id_ = *id});
            if (snapshot && snapshot.value().body_.last_transaction_id_) {
                auto update = sdk.get_account_changes(
                    {.account_id_ = *id, .since_transaction_id_ = *snapshot.value().body_.last_transaction_id_});
                if (update) {
                    std::cout << json(update.value().body_).dump(2) << '\n';
                }
            }
        }
    }
}
