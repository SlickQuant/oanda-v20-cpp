#include <atomic>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <oanda/v20/stream.hpp>
#include <slick/net/http_stream.hpp>

namespace oanda::v20 {
namespace {
// Separates record decoding failures from exceptions thrown by user callbacks.
struct decode_failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};
template <class F> auto decode_event(F&& f) {
    try {
        return f();
    } catch (const std::exception& e) {
        throw decode_failure(e.what());
    }
}
} // namespace
struct stream::impl : std::enable_shared_from_this<impl> {
    client_config config_;
    wire_request wire_;
    stream_callbacks callbacks_;
    std::function<void(const json&)> event_;
    boost::asio::any_io_executor executor_;
    boost::asio::steady_timer timer_;
    // Armed by close() while the stream is active. Its pending handler keeps the impl alive until disconnected()
    // cancels it, so callbacks outlive ~stream. A handler is dropped when its executor dies; a member
    // self-reference would not be.
    boost::asio::steady_timer close_wait_;
    detail::line_decoder decoder_;
    std::shared_ptr<slick::net::HttpStream> transport_;
    metadata metadata_;
    std::atomic<bool> stopping_{false}; // Set by close() on the caller thread before the strand sees it.
    // reopen_: open() arrived while the session was still closing, so a new one starts after its disconnect.
    bool active_ = false, reopen_ = false, slot_ = false, reported_error_ = false;
    impl(client_config c, wire_request w, stream_callbacks cb, stream_options o, std::function<void(const json&)> e)
        : config_(std::move(c)), wire_(std::move(w)), callbacks_(std::move(cb)), event_(std::move(e)),
          executor_(boost::asio::make_strand(o.executor_ ? o.executor_ : detail::default_executor())),
          timer_(executor_), close_wait_(executor_), decoder_(o.record_limit_) {
        detail::validate_config(config_);
        if (!config_.limiter_) {
            config_.limiter_ = detail::default_limiter();
        }
    }
    ~impl() {
        if (slot_) {
            config_.limiter_->release_stream();
        }
        if (transport_) {
            transport_->close();
        }
    }
    void fail(error error) {
        if (reported_error_) {
            return;
        }
        reported_error_ = true;
        stopping_ = true;
        if (callbacks_.error_) {
            try {
                callbacks_.error_(error);
            } catch (...) {
            }
        }
        if (transport_) {
            transport_->close();
        }
    }
    void disconnected() {
        if (!active_) {
            return;
        }
        close_wait_.cancel();
        if (decoder_.incomplete() && !stopping_) {
            fail({error_kind::decoding, "Stream ended with an incomplete JSON record"});
        }
        active_ = false;
        if (slot_) {
            config_.limiter_->release_stream();
            slot_ = false;
        }
        decoder_.reset();
        if (callbacks_.disconnected_) {
            try {
                callbacks_.disconnected_();
            } catch (...) {
            }
        }
        // Started here rather than posted, so a close() queued after the open() that asked for it still ends it.
        // HttpStream delivers one disconnect per open() on this strand, so nothing of the old session is left.
        if (reopen_) {
            reopen_ = false;
            start();
        }
    }
    void initialize() {
        std::weak_ptr<impl> weak = shared_from_this();
        transport_ = std::make_shared<slick::net::HttpStream>(
            executor_, detail::origin(config_, true) + wire_.target_,
            [weak] {
                if (auto self = weak.lock(); self && !self->stopping_ && self->callbacks_.connected_) {
                    try {
                        self->callbacks_.connected_(self->metadata_);
                    } catch (const std::exception& e) {
                        self->fail({error_kind::callback, e.what()});
                    } catch (...) {
                        self->fail({error_kind::callback, "Stream connected callback threw"});
                    }
                }
            },
            [weak] {
                if (auto self = weak.lock()) {
                    self->disconnected();
                }
            },
            [weak](const char* bytes, std::size_t size) {
                if (auto self = weak.lock(); self && !self->stopping_) {
                    try {
                        self->decoder_.feed({bytes, size}, [&](const json& j) {
                            require_object(j);
                            try {
                                self->event_(j);
                            } catch (const decode_failure&) {
                                throw;
                            } catch (const std::exception& e) {
                                self->fail({error_kind::callback, e.what()});
                            } catch (...) {
                                self->fail({error_kind::callback, "Stream event callback threw"});
                            }
                            return !self->stopping_ &&
                                   self->transport_->status() != slick::net::HttpStream::Status::DISCONNECTED;
                        });
                    } catch (const std::exception& e) {
                        self->fail({error_kind::decoding, e.what()});
                    }
                }
            },
            [weak](std::string message) {
                if (auto self = weak.lock(); self && !self->stopping_) {
                    self->fail({error_kind::transport, std::move(message)});
                }
            },
            detail::headers(config_),
            [weak](const slick::net::Http::Response& response) {
                if (auto self = weak.lock()) {
                    self->metadata_ = {response.result_code, response.headers};
                    if (!response.is_ok()) {
                        self->fail(detail::http_error(response));
                    }
                }
            });
    }
    void start() {
        active_ = true;
        stopping_ = false;
        reported_error_ = false;
        decoder_.reset();
        if (!config_.limiter_->acquire_stream()) {
            fail({error_kind::validation, "Active stream limit reached"});
            disconnected();
            return;
        }
        slot_ = true;
        timer_.expires_at(config_.limiter_->reserve_connection());
        timer_.async_wait([self = shared_from_this()](auto ec) {
            if (ec || self->stopping_) {
                self->disconnected();
                return;
            }
            self->transport_->open();
        });
    }
    void open() {
        boost::asio::post(executor_, [self = shared_from_this()] {
            if (!self->active_) {
                self->start();
            } else if (self->stopping_) {
                self->reopen_ = true;
            }
        });
    }
    void close() {
        boost::asio::post(executor_, [self = shared_from_this()] {
            self->stopping_ = true;
            self->reopen_ = false;
            if (self->active_) {
                self->close_wait_.expires_at(boost::asio::steady_timer::time_point::max());
                self->close_wait_.async_wait([self](auto) {});
            }
            self->timer_.cancel();
            self->transport_->close();
        });
    }
};
stream::stream(std::shared_ptr<impl> impl) : impl_(std::move(impl)) {
    impl_->initialize();
}
stream::~stream() {
    close();
}
void stream::open() {
    impl_->open();
}
void stream::close() {
    impl_->stopping_ = true;
    impl_->transport_->close();
    impl_->close();
}
std::unique_ptr<stream> stream::pricing(client_config config, stream_pricing_request request,
                                        std::function<void(const pricing_event&)> on_event, stream_callbacks callbacks,
                                        stream_options options) {
    if (!on_event) {
        throw std::invalid_argument("Pricing event callback is required");
    }
    auto event = [on_event = std::move(on_event)](const json& j) {
        auto decoded = decode_event([&]() -> pricing_event {
            auto type = j.value("type", std::string{});
            if (type == "HEARTBEAT") {
                return j.get<pricing_heartbeat>();
            }
            if (type == "PRICE" || (type.empty() && j.contains("instrument"))) {
                return j.get<client_price>();
            }
            return unknown_object{j};
        });
        on_event(decoded);
    };
    return std::unique_ptr<stream>(
        new stream(std::make_shared<impl>(std::move(config), endpoint<stream_pricing_request>::build(request),
                                          std::move(callbacks), std::move(options), std::move(event))));
}
std::unique_ptr<stream> stream::transactions(client_config config, stream_transactions_request request,
                                             std::function<void(const transaction_event&)> on_event,
                                             stream_callbacks callbacks, stream_options options) {
    if (!on_event) {
        throw std::invalid_argument("Transaction event callback is required");
    }
    auto event = [on_event = std::move(on_event)](const json& j) {
        auto decoded = decode_event([&]() -> transaction_event {
            if (j.value("type", std::string{}) == "HEARTBEAT") {
                return j.get<transaction_heartbeat>();
            }
            return j.get<transaction>();
        });
        on_event(decoded);
    };
    return std::unique_ptr<stream>(
        new stream(std::make_shared<impl>(std::move(config), endpoint<stream_transactions_request>::build(request),
                                          std::move(callbacks), std::move(options), std::move(event))));
}
} // namespace oanda::v20
