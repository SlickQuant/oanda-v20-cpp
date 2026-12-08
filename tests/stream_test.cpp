#include "test_server.hpp"
#include <atomic>
#include <boost/asio/io_context.hpp>
#include <future>
#include <gtest/gtest.h>
#include <mutex>
#include <oanda/v20/stream.hpp>
using namespace oanda::v20;
using namespace std::chrono_literals;

TEST(stream_framing, fragmented_and_coalesced_records) {
    detail::line_decoder decoder(1024);
    std::vector<json> records;
    auto emit = [&](const json& j) {
        records.push_back(j);
        return true;
    };
    decoder.feed("{\"type\":\"PRI", emit);
    decoder.feed("CE\"}\n{\"type\":\"HEARTBEAT\"}\r\n\n", emit);
    ASSERT_EQ(records.size(), 2);
    EXPECT_EQ(records[0]["type"], "PRICE");
    EXPECT_FALSE(decoder.incomplete());
}
TEST(stream_framing, limits_apply_per_record_and_incomplete_is_detected) {
    detail::line_decoder decoder(2);
    int count = 0;
    decoder.feed("{}\n{}\n{}\n", [&](auto&) {
        ++count;
        return true;
    });
    EXPECT_EQ(count, 3);
    EXPECT_THROW(decoder.feed("123",
                              [](auto&) {
                                  return true;
                              }),
                 std::length_error);
    decoder.reset();
    decoder.feed("{", [](auto&) {
        return true;
    });
    EXPECT_TRUE(decoder.incomplete());
}
TEST(streams, pricing_and_heartbeat_use_typed_events_and_metadata) {
    test_server server([](auto&) {
        script s;
        s.stream_ = {"{\"type\":\"PRICE\",\"instrument\":\"EUR_",
                     "USD\",\"bids\":[]}\n{\"type\":\"HEARTBEAT\",\"time\":\"2026-12-05T00:00:00Z\"}\n"};
        return s;
    });
    std::promise<void> done;
    auto future = done.get_future();
    std::vector<pricing_event> events;
    std::vector<error> errors;
    metadata metadata;
    stream_callbacks callbacks;
    callbacks.connected_ = [&](const auto& m) {
        metadata = m;
    };
    callbacks.error_ = [&](auto& e) {
        errors.push_back(e);
    };
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    auto stream = stream::pricing(
        server.config(), {"account", std::vector<std::string>{"EUR_USD"}},
        [&](auto& e) {
            events.push_back(e);
        },
        callbacks);
    stream->open();
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    ASSERT_EQ(events.size(), 2);
    EXPECT_TRUE(errors.empty());
    EXPECT_TRUE(std::holds_alternative<oanda::v20::client_price>(events[0]));
    EXPECT_TRUE(std::holds_alternative<oanda::v20::pricing_heartbeat>(events[1]));
    EXPECT_EQ(metadata.header("RequestID"), "stream-id");
    EXPECT_EQ(server.requests()[0].target_, "/v3/accounts/account/pricing/stream?instruments=EUR_USD");
}
TEST(streams, transactions_and_unknown_types_are_preserved) {
    test_server server([](auto&) {
        script s;
        s.stream_ = {"{\"type\":\"ORDER_FILL\",\"id\":\"9\"}\n{\"type\":\"FUTURE_TRANSACTION\",\"x\":7}\n{\"type\":"
                     "\"HEARTBEAT\",\"lastTransactionID\":\"9\"}\n"};
        return s;
    });
    std::promise<void> done;
    auto future = done.get_future();
    std::vector<transaction_event> events;
    stream_callbacks callbacks;
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    auto stream = stream::transactions(
        server.config(), {"account"},
        [&](auto& e) {
            events.push_back(e);
        },
        callbacks);
    stream->open();
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    ASSERT_EQ(events.size(), 3);
    EXPECT_TRUE(std::holds_alternative<oanda::v20::order_fill_transaction>(
        std::get<oanda::v20::transaction>(events[0]).value_));
    EXPECT_TRUE(
        std::holds_alternative<oanda::v20::unknown_object>(std::get<oanda::v20::transaction>(events[1]).value_));
    EXPECT_TRUE(std::holds_alternative<oanda::v20::transaction_heartbeat>(events[2]));
}
TEST(streams, malformed_and_incomplete_records_fail_once) {
    for (auto payload : {std::string("invalid\n"), std::string("{\"type\":\"HEARTBEAT\"")}) {
        test_server server([&](auto&) {
            script s;
            s.stream_ = {payload};
            return s;
        });
        std::promise<void> done;
        auto future = done.get_future();
        std::vector<error> errors;
        stream_callbacks callbacks;
        callbacks.disconnected_ = [&] {
            done.set_value();
        };
        callbacks.error_ = [&](auto& e) {
            errors.push_back(e);
        };
        auto stream = stream::transactions(server.config(), {"account"}, [](auto&) {}, callbacks);
        stream->open();
        ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
        ASSERT_EQ(errors.size(), 1);
        EXPECT_EQ(errors[0].kind_, error_kind::decoding);
    }
}
TEST(streams, nested_decode_failure_is_decoding_not_callback_error) {
    test_server server([](auto&) {
        script s;
        s.stream_ = {"{\"type\":\"PRICE\",\"instrument\":\"EUR_USD\",\"bids\":[1]}\n"};
        return s;
    });
    std::promise<void> done;
    auto future = done.get_future();
    std::vector<error> errors;
    int events = 0;
    stream_callbacks callbacks;
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    callbacks.error_ = [&](auto& e) {
        errors.push_back(e);
    };
    auto stream = stream::pricing(
        server.config(), {"account", std::vector<std::string>{"EUR_USD"}},
        [&](auto&) {
            ++events;
        },
        callbacks);
    stream->open();
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(events, 0);
    ASSERT_EQ(errors.size(), 1);
    EXPECT_EQ(errors[0].kind_, error_kind::decoding);
}
TEST(streams, callback_exception_terminates_subscription) {
    test_server server([](auto&) {
        script s;
        s.stream_ = {"{\"type\":\"HEARTBEAT\"}\n{\"type\":\"HEARTBEAT\"}\n"};
        return s;
    });
    std::promise<void> done;
    auto future = done.get_future();
    std::vector<error> errors;
    int events = 0;
    stream_callbacks callbacks;
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    callbacks.error_ = [&](auto& e) {
        errors.push_back(e);
    };
    auto stream = stream::transactions(
        server.config(), {"account"},
        [&](auto&) {
            ++events;
            throw std::runtime_error("consumer failed");
        },
        callbacks);
    stream->open();
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(events, 1);
    ASSERT_EQ(errors.size(), 1);
    EXPECT_EQ(errors[0].kind_, error_kind::callback);
}
TEST(streams, http_error_includes_body_and_request_id) {
    test_server server([](auto&) {
        return script{401, R"({"errorMessage":"unauthorized"})", {{"RequestID", "failed-stream"}}};
    });
    std::promise<void> done;
    auto future = done.get_future();
    std::vector<error> errors;
    stream_callbacks callbacks;
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    callbacks.error_ = [&](auto& e) {
        errors.push_back(e);
    };
    auto stream = stream::transactions(server.config(), {"account"}, [](auto&) {}, callbacks);
    stream->open();
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    ASSERT_EQ(errors.size(), 1);
    EXPECT_EQ(errors[0].kind_, error_kind::http);
    EXPECT_EQ(errors[0].message_, "unauthorized");
    EXPECT_EQ(errors[0].metadata_.header("requestid"), "failed-stream");
}
TEST(streams, close_before_connect_and_destroy_release_slots) {
    test_server server([](auto&) {
        return script{};
    });
    auto config = server.config();
    config.limiter_ = std::make_shared<rate_limiter>(500ms, 0ms, 1);
    config.limiter_->reserve_connection();
    std::promise<void> done;
    auto future = done.get_future();
    stream_callbacks callbacks;
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    auto stream = stream::transactions(config, {"account"}, [](auto&) {}, callbacks);
    stream->open();
    stream->close();
    ASSERT_EQ(future.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(server.requests().empty());
    EXPECT_TRUE(config.limiter_->acquire_stream());
    config.limiter_->release_stream();
    stream.reset();
}
TEST(streams, destroying_active_stream_delivers_disconnect_and_releases_state) {
    for (bool close_first : {false, true}) {
        test_server server([](auto&) {
            script s;
            s.stream_ = {"{\"type\":\"HEARTBEAT\"}\n"};
            s.fragment_delay_ = 10s;
            return s;
        });
        boost::asio::io_context io;
        auto config = server.config();
        config.limiter_ = std::make_shared<rate_limiter>(0ms, 0ms, 1);
        bool connected = false;
        int disconnected = 0;
        auto state = std::make_shared<int>(0);
        std::weak_ptr<int> weak_state = state;
        stream_callbacks callbacks;
        callbacks.connected_ = [&](auto&) {
            connected = true;
        };
        // state is captured only so weak_state shows when the stream releases its callbacks.
        callbacks.disconnected_ = [&, state] {
            ++disconnected;
        };
        stream_options options;
        options.executor_ = io.get_executor();
        auto subscription = stream::transactions(config, {"account"}, [](auto&) {}, std::move(callbacks), options);
        state.reset();
        subscription->open();
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!connected && std::chrono::steady_clock::now() < deadline) {
            io.run_one_for(50ms);
        }
        ASSERT_TRUE(connected);
        if (close_first) {
            subscription->close();
        }
        subscription.reset();
        io.restart();
        io.run_for(1s);
        EXPECT_EQ(disconnected, 1);
        EXPECT_TRUE(weak_state.expired());
        EXPECT_TRUE(config.limiter_->acquire_stream());
        config.limiter_->release_stream();
    }
}
TEST(streams, subscription_reopens_after_disconnect) {
    test_server server([](auto&) {
        script s;
        s.stream_ = {"{\"type\":\"HEARTBEAT\",\"time\":\"2026-12-05T00:00:00Z\"}\n"};
        return s;
    });
    std::atomic<int> events{0}, disconnects{0};
    std::promise<void> first, second;
    stream_callbacks callbacks;
    callbacks.disconnected_ = [&] {
        (++disconnects == 1 ? first : second).set_value();
    };
    auto subscription = stream::transactions(
        server.config(), {"account"},
        [&](auto&) {
            ++events;
        },
        callbacks);
    subscription->open();
    ASSERT_EQ(first.get_future().wait_for(3s), std::future_status::ready);
    subscription->open();
    ASSERT_EQ(second.get_future().wait_for(3s), std::future_status::ready);
    EXPECT_EQ(events, 2);
    EXPECT_EQ(server.requests().size(), 2u);
}
// open() runs while close() is still settling, so it has to wait for the disconnect; a later close() cancels it.
TEST(streams, open_while_closing_reopens_after_disconnect) {
    for (bool close_again : {false, true}) {
        test_server server([](auto&) {
            script s;
            s.stream_ = {"{\"type\":\"HEARTBEAT\"}\n"};
            s.fragment_delay_ = 10s;
            return s;
        });
        boost::asio::io_context io;
        int connected = 0, disconnected = 0, events = 0;
        stream_callbacks callbacks;
        callbacks.connected_ = [&](auto&) {
            ++connected;
        };
        callbacks.disconnected_ = [&] {
            ++disconnected;
        };
        stream_options options;
        options.executor_ = io.get_executor();
        auto subscription = stream::transactions(
            server.config(), {"account"},
            [&](auto&) {
                ++events;
            },
            callbacks, options);
        auto run_until = [&](auto done) {
            const auto deadline = std::chrono::steady_clock::now() + 3s;
            while (!done() && std::chrono::steady_clock::now() < deadline) {
                io.run_one_for(50ms);
            }
        };
        subscription->open();
        run_until([&] {
            return events == 1;
        });
        ASSERT_EQ(connected, 1);
        // Parks the session on the read the server leaves idle. A session step still queued would see the closed
        // generation and disconnect before the posted open(), which then starts a new session.
        io.run_for(100ms);
        subscription->close();
        subscription->open();
        if (close_again) {
            subscription->close();
        }
        run_until([&] {
            return close_again ? disconnected == 1 : connected == 2;
        });
        io.run_for(200ms);
        EXPECT_EQ(connected, close_again ? 1 : 2);
        EXPECT_EQ(disconnected, 1);
        EXPECT_EQ(server.requests().size(), close_again ? 1u : 2u);
        subscription.reset();
        io.restart();
        io.run_for(500ms);
    }
}
TEST(streams, http_error_body_is_capped_at_64_kib) {
    test_server server([](auto&) {
        return script{400, std::string(100 * 1024, 'x')};
    });
    std::promise<void> done;
    std::vector<error> errors;
    stream_callbacks callbacks;
    callbacks.error_ = [&](const error& e) {
        errors.push_back(e);
    };
    callbacks.disconnected_ = [&] {
        done.set_value();
    };
    auto subscription = stream::transactions(server.config(), {"account"}, [](auto&) {}, callbacks);
    subscription->open();
    ASSERT_EQ(done.get_future().wait_for(3s), std::future_status::ready);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].kind_, error_kind::http);
    EXPECT_EQ(errors[0].raw_body_.size(), 64u * 1024);
}
TEST(streams, stream_cap_reports_validation_error_and_disconnect) {
    test_server server([](auto&) {
        script s;
        s.stream_ = {"{\"type\":\"HEARTBEAT\"}\n"};
        s.fragment_delay_ = 10s;
        return s;
    });
    auto config = server.config();
    config.limiter_ = std::make_shared<rate_limiter>(0ms, 0ms, 1);
    std::promise<void> connected;
    stream_callbacks first_callbacks;
    first_callbacks.connected_ = [&](auto&) {
        connected.set_value();
    };
    auto first = stream::transactions(config, {"account"}, [](auto&) {}, first_callbacks);
    first->open();
    ASSERT_EQ(connected.get_future().wait_for(3s), std::future_status::ready);
    std::vector<error> errors;
    std::promise<void> refused;
    stream_callbacks second_callbacks;
    second_callbacks.error_ = [&](const error& e) {
        errors.push_back(e);
    };
    second_callbacks.disconnected_ = [&] {
        refused.set_value();
    };
    auto second = stream::transactions(config, {"account"}, [](auto&) {}, second_callbacks);
    second->open();
    ASSERT_EQ(refused.get_future().wait_for(3s), std::future_status::ready);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_EQ(errors[0].kind_, error_kind::validation);
    EXPECT_EQ(server.requests().size(), 1u);
}
TEST(streams, destroyed_executor_releases_closing_stream) {
    test_server server([](auto&) {
        return script{};
    });
    auto config = server.config();
    config.limiter_ = std::make_shared<rate_limiter>(1h, 0ms, 1);
    config.limiter_->reserve_connection(); // The next connection is an hour away, so open() parks on its timer.
    {
        boost::asio::io_context io;
        stream_options options;
        options.executor_ = io.get_executor();
        auto subscription = stream::transactions(config, {"account"}, [](auto&) {}, stream_callbacks{}, options);
        subscription->open();
        io.poll();
        ASSERT_FALSE(config.limiter_->acquire_stream()); // open() holds the only slot.
        subscription.reset();
        ASSERT_EQ(io.poll_one(), 1u); // Runs close() but not the cancelled timer's completion.
    } // Destroying the io_context drops the handlers before the stream sees its disconnect.
    EXPECT_TRUE(config.limiter_->acquire_stream());
    config.limiter_->release_stream();
}
