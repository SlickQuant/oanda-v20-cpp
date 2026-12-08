#pragma once
#include <oanda/v20/client.hpp>

namespace oanda::v20 {
using pricing_event = std::variant<client_price, pricing_heartbeat, unknown_object>;
using transaction_event = std::variant<transaction, transaction_heartbeat>;
struct stream_callbacks {
    std::function<void(const metadata&)> connected_;
    std::function<void()> disconnected_;
    std::function<void(const error&)> error_;
};
struct stream_options {
    std::size_t record_limit_ = 1024 * 1024;
    boost::asio::any_io_executor executor_;
};

// Callbacks are serialized per subscription. Keep the state they reference alive through disconnection, which can
// arrive after the stream object is gone. A callback exception ends the subscription and reaches the error callback.
class stream {
public:
    static std::unique_ptr<stream> pricing(client_config, stream_pricing_request,
                                           std::function<void(const pricing_event&)>, stream_callbacks = {},
                                           stream_options = {});
    static std::unique_ptr<stream> transactions(client_config, stream_transactions_request,
                                                std::function<void(const transaction_event&)>, stream_callbacks = {},
                                                stream_options = {});
    ~stream();
    stream(const stream&) = delete;
    stream& operator=(const stream&) = delete;
    // While a close is still settling, open() reconnects after its disconnect; a later close() cancels that.
    void open();
    void close();

private:
    struct impl;
    explicit stream(std::shared_ptr<impl>);
    std::shared_ptr<impl> impl_;
};
namespace detail {
// Framing operates on decoded HTTP body bytes, independent of TCP/chunk boundaries.
class line_decoder {
public:
    explicit line_decoder(std::size_t limit) : limit_(limit) {
        if (!limit) {
            throw std::invalid_argument("Invalid record limit");
        }
    }
    template <class F> void feed(std::string_view bytes, F&& emit) {
        while (!bytes.empty()) {
            const auto end = bytes.find('\n');
            const auto n = end == std::string_view::npos ? bytes.size() : end;
            if (pending_.size() + n > limit_) {
                throw std::length_error("Stream record exceeds limit");
            }
            pending_.append(bytes.substr(0, n));
            bytes.remove_prefix(n);
            if (end == std::string_view::npos) {
                break;
            }
            bytes.remove_prefix(1);
            if (!pending_.empty() && pending_.back() == '\r') {
                pending_.pop_back();
            }
            if (!pending_.empty()) {
                // Swap rather than move, so both buffers keep their capacity across records.
                record_.swap(pending_);
                pending_.clear();
                auto parsed = json::parse(record_);
                if (!emit(parsed)) {
                    return;
                }
            }
        }
    }
    bool incomplete() const noexcept {
        return !pending_.empty();
    }
    void reset() {
        pending_.clear();
    }

private:
    std::size_t limit_;
    std::string pending_, record_;
};
} // namespace detail
} // namespace oanda::v20
