#include <gtest/gtest.h>
#include <oanda/v20/types.hpp>
// Regression: GCC gnu++ predefines unix/linux as 1, so generated enums must not use them.
#pragma push_macro("unix")
#pragma push_macro("linux")
#undef unix
#undef linux
#define unix 1
#define linux 1
#include <oanda/v20/models.hpp>
#pragma pop_macro("linux")
#pragma pop_macro("unix")
#include <oanda/v20/detail.hpp>
using namespace oanda::v20;

TEST(models, decimal_and_nanosecond_strings_round_trip) {
    json j = {{"id", "184467440737095516160"},
              {"price", "1.234567890123456789"},
              {"openTime", "2026-12-05T12:34:56.123456789Z"},
              {"currentUnits", "-0.000001"}};
    auto trade = j.get<oanda::v20::trade>();
    EXPECT_EQ(*trade.price_, "1.234567890123456789");
    EXPECT_EQ(json(trade), j);
}
TEST(models, dependent_orders_preserve_omitted_null_and_value) {
    set_trade_dependent_orders_body body;
    body.stop_loss_ = nullptr;
    take_profit_details tp;
    tp.price_ = "1.50000";
    body.take_profit_ = tp;
    auto j = json(body);
    EXPECT_TRUE(j["stopLoss"].is_null());
    EXPECT_FALSE(j.contains("trailingStopLoss"));
    EXPECT_EQ(j["takeProfit"]["price"], "1.50000");
    auto copy = j.get<oanda::v20::set_trade_dependent_orders_body>();
    EXPECT_TRUE(copy.stop_loss_.is_null());
    EXPECT_FALSE(copy.trailing_stop_loss_.present());
    EXPECT_EQ(json(copy), j);
}
TEST(models, tagged_variants_use_oanda_type_names) {
    auto j = json::parse(R"({"type":"LIMIT","id":"12","price":"1.20000","futureField":{"x":1}})");
    auto order = j.get<oanda::v20::order>();
    ASSERT_TRUE(std::holds_alternative<oanda::v20::limit_order>(order.value_));
    EXPECT_EQ(json(order), j);
    auto transaction = json::parse(R"({"type":"ORDER_FILL","id":"15"})").get<oanda::v20::transaction>();
    EXPECT_TRUE(std::holds_alternative<oanda::v20::order_fill_transaction>(transaction.value_));
    auto reset = json::parse(R"({"type":"RESET_RESETTABLE_PL"})").get<oanda::v20::transaction>();
    EXPECT_TRUE(std::holds_alternative<oanda::v20::reset_resettable_pl_transaction>(reset.value_));
}
TEST(models, unknown_variants_and_enum_values_survive) {
    json j = {{"type", "FUTURE_ORDER"}, {"newField", 42}};
    auto order = j.get<oanda::v20::order>();
    EXPECT_TRUE(std::holds_alternative<oanda::v20::unknown_object>(order.value_));
    EXPECT_EQ(json(order), j);
    auto trade = json::parse(R"({"state":"FUTURE_STATE"})").get<oanda::v20::trade>();
    EXPECT_EQ(trade.state_->text_, "FUTURE_STATE");
    EXPECT_EQ(json(trade)["state"], "FUTURE_STATE");
}
TEST(models, extra_holds_only_undeclared_keys) {
    const json declared = {{"o", "1.1"}, {"h", "1.2"}};
    const auto plain = declared.get<candlestick_data>();
    EXPECT_TRUE(plain.extra_.is_null());
    EXPECT_EQ(json(plain), declared);
    const json mixed = {{"o", "1.1"}, {"future", {{"x", 1}}}};
    auto data = mixed.get<candlestick_data>();
    EXPECT_EQ(data.extra_, json({{"future", {{"x", 1}}}}));
    EXPECT_EQ(json(data), mixed);
    data.extra_["h"] = "stale"; // An absent field wins over a same-named extra_ key.
    EXPECT_FALSE(json(data).contains("h"));
}
TEST(models, market_and_guaranteed_order_requests_are_typed) {
    market_order_request market;
    market.instrument_ = "EUR_USD";
    market.units_ = "-1";
    market.time_in_force_ = time_in_force_value::fok;
    create_order_body body;
    body.order_ = order_request{market};
    auto j = json(body);
    EXPECT_EQ(j["order"]["type"], "MARKET");
    EXPECT_EQ(j["order"]["timeInForce"], "FOK");
    guaranteed_stop_loss_order_request stop;
    stop.trade_id_ = "12";
    stop.distance_ = "0.001";
    EXPECT_EQ(json(stop)["type"], "GUARANTEED_STOP_LOSS");
    EXPECT_TRUE(std::holds_alternative<oanda::v20::guaranteed_stop_loss_order>(
        json::parse(R"({"type":"GUARANTEED_STOP_LOSS"})").get<oanda::v20::order>().value_));
}
TEST(models, malformed_field_types_are_rejected) {
    EXPECT_THROW(json::parse(R"({"price":1.234})").get<oanda::v20::trade>(), json::exception);
    EXPECT_THROW(json::array().get<oanda::v20::account>(), std::invalid_argument);
}
