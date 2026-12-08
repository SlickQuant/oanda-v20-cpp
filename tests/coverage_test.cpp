#include <fstream>
#include <gtest/gtest.h>
#include <oanda/v20/client.hpp>
#include <regex>
#include <set>
using namespace oanda::v20;
namespace {
std::set<std::string> verified;
template <class R> void check(R request, const char* method, const char* target, bool stream = false) {
    auto w = endpoint<R>::build(request);
    EXPECT_EQ(w.method_, method);
    EXPECT_EQ(w.target_, target);
    EXPECT_EQ(w.stream_, stream);
    verified.insert(w.method_ + " " + w.target_.substr(0, w.target_.find('?')));
    using response_body_type = typename endpoint<R>::response_type;
    // Every binding has a linked response decoder and rejects a non-object body.
    EXPECT_THROW(json::array().get<response_body_type>(), std::invalid_argument);
}
} // namespace
TEST(coverage, every_endpoint_has_wire_and_decoder_contract) {
    verified.clear();
    check(get_instrument_candles_request{"EUR_USD"}, "GET", "/v3/instruments/EUR_USD/candles");
    check(get_instrument_price_request{"EUR_USD"}, "GET", "/v3/instruments/EUR_USD/price");
    check(get_instrument_price_range_request{"EUR_USD", "1"}, "GET", "/v3/instruments/EUR_USD/price/range?from=1");
    check(get_order_book_request{"EUR_USD"}, "GET", "/v3/instruments/EUR_USD/orderBook");
    check(get_position_book_request{"EUR_USD"}, "GET", "/v3/instruments/EUR_USD/positionBook");
    check(list_positions_request{"account"}, "GET", "/v3/accounts/account/positions");
    check(list_open_positions_request{"account"}, "GET", "/v3/accounts/account/openPositions");
    check(get_position_request{"account", "EUR_USD"}, "GET", "/v3/accounts/account/positions/EUR_USD");
    check(close_position_request{"account", "EUR_USD"}, "PUT", "/v3/accounts/account/positions/EUR_USD/close");
    check(list_trades_request{"account"}, "GET", "/v3/accounts/account/trades");
    check(list_open_trades_request{"account"}, "GET", "/v3/accounts/account/openTrades");
    check(get_trade_request{"account", "trade"}, "GET", "/v3/accounts/account/trades/trade");
    check(close_trade_request{"account", "trade"}, "PUT", "/v3/accounts/account/trades/trade/close");
    check(set_trade_client_extensions_request{"account", "trade"}, "PUT",
          "/v3/accounts/account/trades/trade/clientExtensions");
    check(set_trade_dependent_orders_request{"account", "trade"}, "PUT", "/v3/accounts/account/trades/trade/orders");
    check(list_accounts_request{}, "GET", "/v3/accounts");
    check(get_account_request{"account"}, "GET", "/v3/accounts/account");
    check(get_account_summary_request{"account"}, "GET", "/v3/accounts/account/summary");
    check(get_account_instruments_request{"account"}, "GET", "/v3/accounts/account/instruments");
    check(configure_account_request{"account"}, "PATCH", "/v3/accounts/account/configuration");
    check(get_account_changes_request{"account", "1"}, "GET", "/v3/accounts/account/changes?sinceTransactionID=1");
    check(list_transactions_request{"account"}, "GET", "/v3/accounts/account/transactions");
    check(get_transaction_request{"account", "1"}, "GET", "/v3/accounts/account/transactions/1");
    check(get_transaction_range_request{"account", "1", "2"}, "GET",
          "/v3/accounts/account/transactions/idrange?from=1&to=2");
    check(get_transactions_since_id_request{"account", "1"}, "GET", "/v3/accounts/account/transactions/sinceid?id=1");
    check(stream_transactions_request{"account"}, "GET", "/v3/accounts/account/transactions/stream", true);
    check(get_user_info_request{"user"}, "GET", "/v3/users/user");
    check(get_external_user_info_request{"user"}, "GET", "/v3/users/user/externalInfo");
    check(get_base_prices_request{}, "GET", "/v3/pricing");
    check(get_price_range_request{"EUR_USD", "1"}, "GET", "/v3/pricing/range?instrument=EUR_USD&from=1");
    check(get_prices_request{"account", {"EUR_USD"}}, "GET", "/v3/accounts/account/pricing?instruments=EUR_USD");
    check(stream_pricing_request{"account", {"EUR_USD"}}, "GET",
          "/v3/accounts/account/pricing/stream?instruments=EUR_USD", true);
    check(get_account_instrument_candles_request{"account", "EUR_USD"}, "GET",
          "/v3/accounts/account/instruments/EUR_USD/candles");
    check(create_order_request{"account"}, "POST", "/v3/accounts/account/orders");
    check(list_orders_request{"account"}, "GET", "/v3/accounts/account/orders");
    check(list_pending_orders_request{"account"}, "GET", "/v3/accounts/account/pendingOrders");
    check(get_order_request{"account", "order"}, "GET", "/v3/accounts/account/orders/order");
    check(replace_order_request{"account", "order"}, "PUT", "/v3/accounts/account/orders/order");
    check(cancel_order_request{"account", "order"}, "PUT", "/v3/accounts/account/orders/order/cancel");
    check(set_order_client_extensions_request{"account", "order"}, "PUT",
          "/v3/accounts/account/orders/order/clientExtensions");
    check(get_latest_candles_request{"account", {"EUR_USD:M1:M"}}, "GET",
          "/v3/accounts/account/candles/latest?candleSpecifications=EUR_USD%3AM1%3AM");
    std::ifstream file(std::string(OANDA_SOURCE_DIR) + "/spec/coverage.json");
    json manifest;
    file >> manifest;
    EXPECT_EQ(verified.size(), manifest.size());
    const std::map<std::string, std::string> values = {{"instrument", "EUR_USD"},   {"accountID", "account"},
                                                       {"tradeSpecifier", "trade"}, {"orderSpecifier", "order"},
                                                       {"transactionID", "1"},      {"userSpecifier", "user"}};
    for (const auto& entry : manifest) {
        auto target = entry["path"].get<std::string>();
        for (const auto& [key, value] : values) {
            auto token = "{" + key + "}";
            auto pos = target.find(token);
            if (pos != std::string::npos) {
                target.replace(pos, token.size(), value);
            }
        }
        EXPECT_TRUE(verified.contains(entry["method"].get<std::string>() + " " + target)) << target;
    }
}
TEST(coverage, encoding_includes_csv_timestamps_and_client_identifiers) {
    get_order_request order{"a/b", "@client?key#x"};
    EXPECT_EQ(endpoint<get_order_request>::build(order).target_, "/v3/accounts/a%2Fb/orders/%40client%3Fkey%23x");
    get_prices_request prices{"account", {"EUR_USD", "USD_JPY"}};
    prices.since_ = "2026-12-05T00:00:00.123456789Z";
    prices.include_home_conversions_ = false;
    EXPECT_EQ(
        endpoint<get_prices_request>::build(prices).target_,
        "/v3/accounts/account/"
        "pricing?instruments=EUR_USD%2CUSD_JPY&since=2026-12-05T00%3A00%3A00.123456789Z&includeHomeConversions=false");
    cancel_order_request cancel{"account", "@client"};
    cancel.client_request_id_ = "request-17";
    auto wire = endpoint<cancel_order_request>::build(cancel);
    ASSERT_EQ(wire.headers_.size(), 1);
    EXPECT_EQ(wire.headers_[0].first, "ClientRequestID");
    EXPECT_EQ(wire.headers_[0].second, "request-17");
    cancel.client_request_id_ = "bad\r\nInjected: value";
    EXPECT_THROW(endpoint<cancel_order_request>::build(cancel), std::invalid_argument);
}
