#include <oanda/v20/client.hpp>
#include <oanda/v20/stream.hpp>
#include <slick/net/tls.hpp>
int main() {
    oanda::v20::market_order_request order;
    order.instrument_ = "EUR_USD";
    order.units_ = "1";
    auto j = oanda::v20::json(order);
    (void)slick::net::tls_context();
    oanda::v20::client_config config;
    config.token_ = "offline";
    oanda::v20::client sdk(config);
    auto invalid = sdk.get_account(); // validation fails before network I/O
    // version.hpp is generated into the build tree, so this also checks that it is installed.
    return j["type"] == "MARKET" && !invalid && !oanda::v20::sdk_version.empty() ? 0 : 1;
}
