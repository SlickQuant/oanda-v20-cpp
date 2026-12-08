#include "test_server.hpp"
#include <boost/asio.hpp>
#include <future>
#include <gtest/gtest.h>
#include <thread>
using namespace oanda::v20;
using namespace std::chrono_literals;

// A copy would share one HTTP/1.1 session, so client is move-only.
static_assert(!std::is_copy_constructible_v<client> && std::is_nothrow_move_constructible_v<client>);

TEST(sdk, reuses_connection_and_preserves_headers) {
    test_server server([](auto&) {
        return script{200,
                      R"({"accounts":[{"id":"001"}]})",
                      {{"RequestID", "request-123"}, {"Link", "</v3/accounts>; rel=next"}}};
    });
    client sdk(server.config());
    for (int i = 0; i < 3; ++i) {
        auto result = sdk.list_accounts();
        ASSERT_TRUE(result);
        EXPECT_EQ(result.value().body_.accounts_->at(0).id_.value(), "001");
        EXPECT_EQ(result.value().metadata_.header("requestid"), "request-123");
        EXPECT_FALSE(result.value().metadata_.header("LINK").empty());
    }
    EXPECT_EQ(server.connections(), 1);
    auto requests = server.requests();
    ASSERT_EQ(requests.size(), 3);
    EXPECT_EQ(requests[0].authorization_, "Bearer test-token");
    EXPECT_EQ(requests[0].datetime_, "RFC3339");
    EXPECT_EQ(sdk_version, OANDA_TEST_PROJECT_VERSION);
    EXPECT_EQ(requests[0].user_agent_, "oanda-v20-cpp/" + std::string(sdk_version));
}
TEST(sdk, execution_styles_have_equivalent_results_and_executor_delivery) {
    test_server server([](auto&) {
        return script{200, R"({"accounts":[{"id":"001"}]})"};
    });
    client sdk(server.config());
    auto sync = sdk.list_accounts();
    ASSERT_TRUE(sync);
    boost::asio::io_context io;
    auto work = boost::asio::make_work_guard(io);
    std::promise<std::thread::id> called;
    auto callback_future = called.get_future();
    sdk.async_list_accounts(
        {},
        [&](auto result) {
            EXPECT_TRUE(result);
            called.set_value(std::this_thread::get_id());
        },
        io.get_executor());
    std::thread runner([&] {
        io.run();
    });
    ASSERT_EQ(callback_future.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(callback_future.get(), runner.get_id());
    auto future = boost::asio::co_spawn(io, sdk.co_list_accounts(), boost::asio::use_future);
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    auto co = future.get();
    ASSERT_TRUE(co);
    EXPECT_EQ(json(co.value().body_), json(sync.value().body_));
    work.reset();
    runner.join();
    EXPECT_EQ(server.connections(), 1);
}
TEST(sdk, rejections_retain_transactions_and_request_id) {
    test_server server([](auto&) {
        return script{
            400,
            R"({"errorCode":"UNITS_INVALID","errorMessage":"Invalid units","orderRejectTransaction":{"type":"MARKET_ORDER_REJECT","id":"9"}})",
            {{"RequestID", "reject-id"}}};
    });
    client sdk(server.config());
    market_order_request order;
    order.instrument_ = "EUR_USD";
    order.units_ = "0";
    create_order_request req;
    req.account_id_ = "account";
    req.body_.order_ = order_request{order};
    auto result = sdk.create_order(req);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind_, error_kind::http);
    EXPECT_EQ(result.error().code_, "UNITS_INVALID");
    EXPECT_EQ(result.error().metadata_.header("RequestID"), "reject-id");
    EXPECT_EQ(result.error().body_["orderRejectTransaction"]["id"], "9");
}
TEST(sdk, transport_failure_never_replays_orders) {
    test_server server([](auto&) {
        script s;
        s.drop_ = true;
        return s;
    });
    client sdk(server.config());
    market_order_request order;
    order.instrument_ = "EUR_USD";
    order.units_ = "1";
    create_order_request req;
    req.account_id_ = "account";
    req.body_.order_ = order_request{order};
    auto result = sdk.create_order(req);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind_, error_kind::transport);
    EXPECT_EQ(server.requests().size(), 1);
    EXPECT_EQ(server.connections(), 1);
}
TEST(sdk, timeout_and_response_size_limit) {
    test_server server([](auto&) {
        script s;
        s.delay_ = 200ms;
        return s;
    });
    auto config = server.config();
    config.timeout_ = 30ms;
    client sdk(config);
    auto r = sdk.list_accounts();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error().kind_, error_kind::transport);
    test_server large([](auto&) {
        script s;
        s.body_ = std::string(2048, 'x');
        return s;
    });
    config = large.config();
    config.response_limit_ = 128;
    client small(config);
    r = small.list_accounts();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error().kind_, error_kind::transport);
}
TEST(sdk, validation_occurs_without_network_and_async_completes) {
    test_server server([](auto&) {
        return script{};
    });
    client sdk(server.config());
    auto result = sdk.get_account();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind_, error_kind::validation);
    std::promise<bool> done;
    auto future = done.get_future();
    sdk.async_get_account({}, [&](auto r) {
        done.set_value(!r && r.error().kind_ == error_kind::validation);
    });
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(future.get());
    EXPECT_TRUE(server.requests().empty());
}
TEST(sdk, pagination_cannot_leak_credentials_to_another_origin) {
    test_server server([](auto&) {
        return script{200, R"({"accounts":[]})"};
    });
    client sdk(server.config());
    EXPECT_FALSE(sdk.get_page<list_accounts_response>("https://evil.example/v3/accounts"));
    EXPECT_FALSE(sdk.get_page<list_accounts_response>(server.origin() + ".evil/v3/accounts"));
    EXPECT_FALSE(sdk.get_page<list_accounts_response>("/v2/accounts"));
    EXPECT_FALSE(sdk.get_page<list_accounts_response>("https://api-fxtrade.oanda.com/v3/accounts"));
    EXPECT_TRUE(server.requests().empty());
    EXPECT_TRUE(sdk.get_page<list_accounts_response>(server.origin() + "/v3/accounts"));
    EXPECT_TRUE(sdk.get_page<list_accounts_response>("/v3/accounts?pageSize=1"));
    // OANDA's own URLs, as Link and pages carry them, go to the override.
    EXPECT_TRUE(sdk.get_page<list_accounts_response>("https://api-fxpractice.oanda.com/v3/accounts?page=2"));
    ASSERT_EQ(server.requests().size(), 3u);
    EXPECT_EQ(server.requests()[1].target_, "/v3/accounts?pageSize=1");
    EXPECT_EQ(server.requests()[2].target_, "/v3/accounts?page=2");
}
TEST(sdk, next_page_url_reads_rel_next_from_link_headers) {
    auto next = [](std::vector<std::pair<std::string, std::string>> headers) {
        return metadata{200, std::move(headers)}.next_page_url();
    };
    EXPECT_EQ(next({}), "");
    EXPECT_EQ(next({{"Link", "</v3/accounts?page=1>; rel=prev"}}), "");
    EXPECT_EQ(next({{"Link", "</v3/trades?ids=1,2>; rel=\"next\""}}), "/v3/trades?ids=1,2");
    EXPECT_EQ(next({{"Link", "</a>; rel=prev, </b>; REL=Next"}}), "/b");
    EXPECT_EQ(next({{"link", "</a>; rel=prev"}, {"LINK", "</b>; rel=next"}}), "/b");
    EXPECT_EQ(next({{"Link", "</a>; title=\"x, rel=next\"; rel=prev, </b>; title=\"y; z\"; rel=\"last next\""}}), "/b");
}
TEST(sdk, endpoint_overrides_must_be_https_origins) {
    client_config config;
    config.token_ = "token";
    for (const char* origin : {"http://127.0.0.1:1", "ftp://example.com", "example.com", "https://example.com/v3",
                               "https://user@example.com", "https://"}) {
        config.rest_origin_ = origin;
        EXPECT_THROW(client{config}, std::invalid_argument) << origin;
    }
    config.rest_origin_ = "HTTPS://example.com:8443/";
    EXPECT_NO_THROW(client{config});
    config.rest_origin_ = "http://127.0.0.1:1";
    config.allow_insecure_origin_ = true;
    EXPECT_NO_THROW(client{config});
}
TEST(sdk, throwing_async_callback_does_not_disturb_later_requests) {
    test_server server([](auto&) {
        return script{};
    });
    client sdk(server.config());
    std::promise<void> called;
    sdk.async_list_accounts({}, [&](auto) {
        called.set_value();
        throw std::runtime_error("callback failure");
    });
    ASSERT_EQ(called.get_future().wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(sdk.list_accounts());
}
TEST(sdk, malformed_success_and_non_json_error_stay_distinct) {
    test_server server([](const auto& req) {
        return req.target_ == "/v3/accounts" ? script{200, "invalid"} : script{429, "rate limited"};
    });
    client sdk(server.config());
    auto bad = sdk.list_accounts();
    ASSERT_FALSE(bad);
    EXPECT_EQ(bad.error().kind_, error_kind::decoding);
    auto limited = sdk.get_account({"account"});
    ASSERT_FALSE(limited);
    EXPECT_EQ(limited.error().metadata_.status_, 429);
    EXPECT_EQ(limited.error().raw_body_, "rate limited");
    EXPECT_EQ(limited.error().message_, "Too Many Requests"); // non-JSON body falls back to reason
}
TEST(sdk, unix_datetime_header_and_dependent_order_null_reach_server) {
    test_server server([](auto&) {
        return script{};
    });
    auto config = server.config();
    config.datetime_format_ = accept_datetime_format_value::unix_;
    client sdk(config);
    set_trade_dependent_orders_request request;
    request.account_id_ = "account";
    request.trade_specifier_ = "@client-trade";
    request.body_.stop_loss_ = nullptr;
    take_profit_details tp;
    tp.price_ = "1.234567890123";
    request.body_.take_profit_ = tp;
    ASSERT_TRUE(sdk.set_trade_dependent_orders(request));
    const auto captured = server.requests();
    ASSERT_EQ(captured.size(), 1);
    EXPECT_EQ(captured[0].datetime_, "UNIX");
    auto document = json::parse(captured[0].body_);
    EXPECT_TRUE(document["stopLoss"].is_null());
    EXPECT_FALSE(document.contains("trailingStopLoss"));
    EXPECT_EQ(document["takeProfit"]["price"], "1.234567890123");
}
TEST(sdk, rate_limiter_reservations_are_shared_and_paced) {
    rate_limiter limiter(500ms, 10ms, 1);
    auto c1 = limiter.reserve_connection(), c2 = limiter.reserve_connection();
    EXPECT_GE(c2 - c1, 500ms);
    auto r1 = limiter.reserve_request(), r2 = limiter.reserve_request();
    EXPECT_GE(r2 - r1, 10ms);
    EXPECT_TRUE(limiter.acquire_stream());
    EXPECT_FALSE(limiter.acquire_stream());
    limiter.release_stream();
    EXPECT_TRUE(limiter.acquire_stream());
}
TEST(sdk, persistent_tls_session_verifies_trust_and_reuses_connection) {
    test_server server(
        [](auto&) {
            return script{200, R"({"accounts":[]})"};
        },
        "IP:127.0.0.1");
    client sdk(server.config());
    EXPECT_TRUE(sdk.list_accounts());
    EXPECT_TRUE(sdk.list_accounts());
    EXPECT_EQ(server.connections(), 1);
}
TEST(sdk, tls_session_rejects_untrusted_certificate_and_wrong_hostname) {
    for (bool trusted : {false, true}) {
        test_server server(
            [](auto&) {
                return script{};
            },
            trusted ? "DNS:wrong.example" : "IP:127.0.0.1", trusted);
        client sdk(server.config());
        auto result = sdk.list_accounts();
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().kind_, error_kind::transport);
        EXPECT_TRUE(server.requests().empty());
    }
}
TEST(sdk, timeout_includes_tls_handshake) {
    // The listener completes TCP connects in its backlog but never answers the handshake.
    test_server plain([](auto&) {
        return script{};
    });
    auto config = plain.config();
    boost::asio::io_context io;
    boost::asio::ip::tcp::acceptor silent(io, {boost::asio::ip::make_address("127.0.0.1"), 0});
    config.rest_origin_ = "https://127.0.0.1:" + std::to_string(silent.local_endpoint().port());
    config.timeout_ = 30ms;
    client sdk(config);
    const auto start = std::chrono::steady_clock::now();
    auto result = sdk.list_accounts();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind_, error_kind::transport);
    // A failure before the deadline would mean the handshake was not waiting under the timeout.
    EXPECT_GE(std::chrono::steady_clock::now() - start, config.timeout_);
}
TEST(sdk, session_close_completes_queued_requests_and_is_not_global) {
    test_server server([](auto&) {
        script s;
        s.delay_ = 100ms;
        return s;
    });
    auto session = std::make_unique<slick::net::HttpSession>(server.origin());
    std::promise<slick::net::Http::Response> first, second;
    auto a = first.get_future(), b = second.get_future();
    session->async_request("GET", "/first", {}, {}, [&](auto r) {
        first.set_value(std::move(r));
    });
    session->async_request("GET", "/second", {}, {}, [&](auto r) {
        second.set_value(std::move(r));
    });
    session->close();
    ASSERT_EQ(a.wait_for(3s), std::future_status::ready);
    ASSERT_EQ(b.wait_for(3s), std::future_status::ready);
    EXPECT_FALSE(a.get().transport_error.empty());
    EXPECT_FALSE(b.get().transport_error.empty());
    client sdk(server.config());
    EXPECT_TRUE(sdk.list_accounts());
}
