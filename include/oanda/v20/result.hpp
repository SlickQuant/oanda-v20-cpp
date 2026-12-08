#pragma once
#include <oanda/v20/types.hpp>
#include <slick/net/http.hpp>

namespace oanda::v20 {
enum class error_kind { validation, transport, http, decoding, callback };
struct metadata {
    std::uint32_t status_ = 0;
    std::vector<std::pair<std::string, std::string>> headers_;
    std::string header(std::string_view name) const;
    // The rel="next" URL from the Link headers, or empty. Pass it to client::get_page().
    std::string next_page_url() const;
};
struct error {
    error_kind kind_ = error_kind::transport;
    std::string message_, code_, raw_body_;
    json body_;
    metadata metadata_;
};
template <class T> struct response {
    T body_;
    metadata metadata_;
};
template <class T> class [[nodiscard]] result {
    std::variant<response<T>, oanda::v20::error> value_;

public:
    result() : value_(oanda::v20::error{error_kind::transport, "Operation did not complete"}) {}
    result(response<T> response) : value_(std::move(response)) {}
    result(oanda::v20::error error) : value_(std::move(error)) {}
    explicit operator bool() const noexcept {
        return std::holds_alternative<response<T>>(value_);
    }
    response<T>& value() {
        return std::get<response<T>>(value_);
    }
    const response<T>& value() const {
        return std::get<response<T>>(value_);
    }
    oanda::v20::error& error() {
        return std::get<oanda::v20::error>(value_);
    }
    const oanda::v20::error& error() const {
        return std::get<oanda::v20::error>(value_);
    }
};
namespace detail {
inline error validation_error(const std::exception& e) {
    return {error_kind::validation, e.what()};
}
error http_error(const slick::net::Http::Response&);
template <class T> result<T> decode(slick::net::Http::Response wire) {
    if (!wire.transport_error.empty() || !wire.is_ok()) {
        return http_error(wire);
    }
    metadata metadata{wire.result_code, std::move(wire.headers)};
    try {
        return response<T>{json::parse(wire.result_text).template get<T>(), std::move(metadata)};
    } catch (const std::exception& e) {
        return error{error_kind::decoding, e.what(), {}, std::move(wire.result_text), {}, std::move(metadata)};
    }
}
} // namespace detail
} // namespace oanda::v20
