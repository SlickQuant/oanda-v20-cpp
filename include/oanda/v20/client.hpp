#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <oanda/v20/endpoints.hpp>
#include <oanda/v20/result.hpp>
#include <oanda/v20/version.hpp>
#include <slick/net/http_session.hpp>

namespace oanda::v20 {
enum class environment { practice, live };
// Share one limiter across clients on the same public IP. The default limiter is process-wide, so other
// applications on that IP have to coordinate on their own.
class rate_limiter {
public:
    explicit rate_limiter(std::chrono::milliseconds connection_interval = std::chrono::milliseconds(500),
                          std::chrono::milliseconds request_interval = std::chrono::milliseconds(10),
                          std::size_t streams = 20);
    std::chrono::steady_clock::time_point reserve_connection();
    std::chrono::steady_clock::time_point reserve_request();
    bool acquire_stream();
    void release_stream();

private:
    // Lock-free: next free slot as steady_clock ticks, and the active stream count.
    using ticks = std::chrono::steady_clock::duration::rep;
    static std::chrono::steady_clock::time_point reserve(std::atomic<ticks>&, std::chrono::milliseconds);
    std::atomic<ticks> connection_{0}, request_{0};
    std::chrono::milliseconds connection_interval_, request_interval_;
    std::size_t max_streams_;
    std::atomic<std::size_t> streams_{0};
};
struct client_config {
    std::string token_;
    environment environment_ = environment::practice;
    std::chrono::milliseconds timeout_{30000};
    std::size_t response_limit_ = 16 * 1024 * 1024;
    accept_datetime_format datetime_format_{accept_datetime_format_value::rfc3339};
    std::shared_ptr<rate_limiter> limiter_;
    // Overrides for proxies and local tests. Do not put credentials in these URLs.
    std::string rest_origin_, stream_origin_;
    // Allows http:// overrides, which send the access token unencrypted. Meant for local tests only.
    bool allow_insecure_origin_ = false;
};
class client {
public:
    explicit client(client_config config);
    // One client is one HTTP/1.1 session. Copies would silently queue behind the same connection.
    client(const client&) = delete;
    client& operator=(const client&) = delete;
    client(client&&) noexcept = default;
    client& operator=(client&&) noexcept = default;
    template <class Request> result<typename endpoint<Request>::response_type> execute(Request request) const {
        using T = typename endpoint<Request>::response_type;
        try {
            return detail::decode<T>(send(endpoint<Request>::build(request)));
        } catch (const std::exception& e) {
            return detail::validation_error(e);
        }
    }
    template <class Request>
    void async_execute(Request request, std::function<void(result<typename endpoint<Request>::response_type>)> callback,
                       boost::asio::any_io_executor executor = {}) const {
        using T = typename endpoint<Request>::response_type;
        try {
            auto wire = endpoint<Request>::build(request);
            send_async(
                std::move(wire),
                [callback](auto response) mutable {
                    invoke_callback(callback, detail::decode<T>(std::move(response)));
                },
                executor);
        } catch (const std::exception& e) {
            post_error(
                [callback = std::move(callback), error = detail::validation_error(e)]() mutable {
                    callback(result<T>{std::move(error)});
                },
                executor);
        }
    }
    template <class Request>
    boost::asio::awaitable<result<typename endpoint<Request>::response_type>> co_execute(Request request) const {
        using T = typename endpoint<Request>::response_type;
        try {
            return decode_awaitable<T>(send_co(endpoint<Request>::build(request)));
        } catch (const std::exception& e) {
            return error_awaitable<T>(detail::validation_error(e));
        }
    }
    // Explicit pagination: accepts only this client's origin and /v3 paths.
    template <class T> result<T> get_page(std::string url) const {
        try {
            return detail::decode<T>(send(page_request(std::move(url))));
        } catch (const std::exception& e) {
            return detail::validation_error(e);
        }
    }
#include <oanda/v20/client_methods.inc>
private:
    struct impl;
    std::shared_ptr<impl> impl_;
    slick::net::Http::Response send(wire_request) const;
    void send_async(wire_request, std::function<void(slick::net::Http::Response)>, boost::asio::any_io_executor) const;
    boost::asio::awaitable<slick::net::Http::Response> send_co(wire_request) const;
    static void post_error(std::function<void()>, boost::asio::any_io_executor);
    // A callback exception is dropped: nothing is left on the stack to receive it.
    template <class F, class... A> static void invoke_callback(F& f, A&&... args) noexcept {
        try {
            f(std::forward<A>(args)...);
        } catch (...) {
        }
    }
    wire_request page_request(std::string) const;
    template <class T>
    static boost::asio::awaitable<result<T>>
    decode_awaitable(boost::asio::awaitable<slick::net::Http::Response> pending) {
        co_return detail::decode<T>(co_await std::move(pending));
    }
    template <class T> static boost::asio::awaitable<result<T>> error_awaitable(error e) {
        co_return e;
    }
};
namespace detail {
std::shared_ptr<rate_limiter> default_limiter();
boost::asio::any_io_executor default_executor();
std::string origin(const client_config&, bool stream);
slick::net::HttpSession::Headers headers(const client_config&);
void validate_config(const client_config&);
} // namespace detail
} // namespace oanda::v20
