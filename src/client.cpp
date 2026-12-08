#include <algorithm>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <oanda/v20/client.hpp>
#include <oanda/v20/detail.hpp>

namespace oanda::v20 {
namespace {
char ascii_lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}
bool iequals(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return ascii_lower(x) == ascii_lower(y);
           });
}
// Accepts only scheme://authority. slick-net's constructors check the host and port.
void validate_origin(std::string_view url, bool allow_insecure) {
    const auto separator = url.find("://");
    const auto scheme = separator == std::string_view::npos ? std::string_view{} : url.substr(0, separator);
    if (iequals(scheme, "http")) {
        if (!allow_insecure) {
            throw std::invalid_argument("An http:// endpoint override requires allow_insecure_origin_");
        }
    } else if (!iequals(scheme, "https")) {
        throw std::invalid_argument("Endpoint override must use https://");
    }
    const auto authority = url.substr(separator + 3);
    if (authority.empty() || authority.find_first_of("/?#@ \t\r\n") != std::string_view::npos) {
        throw std::invalid_argument("Endpoint override must be an origin");
    }
}
std::string default_origin(environment e, bool stream) {
    return std::string("https://") + (stream ? "stream" : "api") +
           (e == environment::practice ? "-fxpractice.oanda.com" : "-fxtrade.oanda.com");
}
std::string_view trim(std::string_view s) noexcept {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t") - first + 1);
}
// Splits off the text before the next c outside double quotes, so a quoted Link parameter may hold ',' or ';'.
std::string_view take_until(std::string_view& s, char c) noexcept {
    bool quoted = false;
    std::size_t i = 0;
    for (; i < s.size() && (quoted || s[i] != c); ++i) {
        if (s[i] == '"') {
            quoted = !quoted;
        }
    }
    const auto piece = s.substr(0, i);
    s.remove_prefix(i < s.size() ? i + 1 : i);
    return piece;
}
// Link parameters look like `; title="a, b"; rel="prev next"`, and rel may list several relation types.
bool rel_next(std::string_view params) noexcept {
    while (!params.empty()) {
        const auto param = trim(take_until(params, ';'));
        const auto eq = param.find('=');
        if (eq == std::string_view::npos || !iequals(trim(param.substr(0, eq)), "rel")) {
            continue;
        }
        auto rel = trim(param.substr(eq + 1));
        if (rel.size() >= 2 && rel.front() == '"' && rel.back() == '"') {
            rel = rel.substr(1, rel.size() - 2);
        }
        while (!rel.empty()) {
            const auto end = rel.find_first_of(" \t");
            if (iequals(rel.substr(0, end), "next")) {
                return true;
            }
            rel.remove_prefix(end == std::string_view::npos ? rel.size() : end + 1);
        }
    }
    return false;
}
} // namespace
std::string metadata::header(std::string_view name) const {
    std::string result;
    for (const auto& [key, value] : headers_) {
        if (iequals(key, name)) {
            if (!result.empty()) {
                result += ", ";
            }
            result += value;
        }
    }
    return result;
}
std::string metadata::next_page_url() const {
    for (const auto& [key, value] : headers_) {
        if (!iequals(key, "Link")) {
            continue;
        }
        // <url>; params, <url>; params. The URL is read up to '>', since its query may hold commas.
        std::string_view rest = value;
        for (auto open = rest.find('<'); open != std::string_view::npos; open = rest.find('<')) {
            const auto close = rest.find('>', open);
            if (close == std::string_view::npos) {
                break;
            }
            const auto url = rest.substr(open + 1, close - open - 1);
            rest.remove_prefix(close + 1);
            if (rel_next(take_until(rest, ','))) {
                return std::string(url);
            }
        }
    }
    return {};
}
rate_limiter::rate_limiter(std::chrono::milliseconds connections, std::chrono::milliseconds requests,
                           std::size_t streams)
    : connection_interval_(connections), request_interval_(requests), max_streams_(streams) {
    if (connections.count() < 0 || requests.count() < 0 || !streams) {
        throw std::invalid_argument("Invalid rate limits");
    }
}
std::chrono::steady_clock::time_point rate_limiter::reserve(std::atomic<ticks>& slot,
                                                            std::chrono::milliseconds interval) {
    using clock = std::chrono::steady_clock;
    const auto step = std::chrono::duration_cast<clock::duration>(interval).count();
    auto current = slot.load(std::memory_order_relaxed);
    ticks next;
    do {
        next = std::max(current, clock::now().time_since_epoch().count());
    } while (!slot.compare_exchange_weak(current, next + step, std::memory_order_relaxed));
    return clock::time_point(clock::duration(next));
}
std::chrono::steady_clock::time_point rate_limiter::reserve_connection() {
    return reserve(connection_, connection_interval_);
}
std::chrono::steady_clock::time_point rate_limiter::reserve_request() {
    return reserve(request_, request_interval_);
}
bool rate_limiter::acquire_stream() {
    auto current = streams_.load(std::memory_order_relaxed);
    do {
        if (current >= max_streams_) {
            return false;
        }
    } while (!streams_.compare_exchange_weak(current, current + 1, std::memory_order_acq_rel));
    return true;
}
void rate_limiter::release_stream() {
    auto current = streams_.load(std::memory_order_relaxed);
    while (current && !streams_.compare_exchange_weak(current, current - 1, std::memory_order_acq_rel)) {
    }
}
namespace detail {
std::shared_ptr<rate_limiter> default_limiter() {
    static auto limiter = std::make_shared<rate_limiter>();
    return limiter;
}
boost::asio::any_io_executor default_executor() {
    static boost::asio::thread_pool pool{2};
    return pool.get_executor();
}
std::string origin(const client_config& c, bool stream) {
    auto url = stream ? c.stream_origin_ : c.rest_origin_;
    if (url.empty()) {
        url = default_origin(c.environment_, stream);
    }
    if (url.ends_with('/')) {
        url.pop_back();
    }
    return url;
}
slick::net::HttpSession::Headers headers(const client_config& c) {
    return {{"Authorization", "Bearer " + c.token_},
            {"Content-Type", "application/json"},
            {"Accept", "application/json"},
            {"Accept-Datetime-Format", c.datetime_format_.text_},
            {"User-Agent", std::string("oanda-v20-cpp/").append(sdk_version)}};
}
void validate_config(const client_config& c) {
    if (c.token_.empty() || c.token_.find_first_of("\r\n") != std::string::npos) {
        throw std::invalid_argument("A nonempty access token is required");
    }
    if (c.datetime_format_.text_ != "RFC3339" && c.datetime_format_.text_ != "UNIX") {
        throw std::invalid_argument("Unsupported datetime format");
    }
    if (c.timeout_.count() <= 0 || !c.response_limit_) {
        throw std::invalid_argument("Invalid client limits");
    }
    for (bool stream : {false, true}) {
        validate_origin(origin(c, stream), c.allow_insecure_origin_);
    }
}
error http_error(const slick::net::Http::Response& r) {
    error e{r.transport_error.empty() ? error_kind::http : error_kind::transport,
            r.transport_error.empty() ? r.reason : r.transport_error,
            {},
            r.result_text,
            {},
            metadata{r.result_code, r.headers}};
    auto body = json::parse(r.result_text, nullptr, false);
    if (!body.is_discarded()) {
        e.body_ = std::move(body);
        if (e.body_.is_object()) {
            if (e.body_.contains("errorCode") && e.body_["errorCode"].is_string()) {
                e.code_ = e.body_["errorCode"].get<std::string>();
            }
            if (e.body_.contains("errorMessage") && e.body_["errorMessage"].is_string()) {
                e.message_ = e.body_["errorMessage"].get<std::string>();
            }
        }
    }
    return e;
}
} // namespace detail
struct client::impl {
    client_config config_;
    std::shared_ptr<slick::net::HttpSession> session_;
    explicit impl(client_config c) : config_(std::move(c)) {
        detail::validate_config(config_);
        if (!config_.limiter_) {
            config_.limiter_ = detail::default_limiter();
        }
        slick::net::HttpSession::Options options;
        options.timeout = config_.timeout_;
        options.body_limit = config_.response_limit_;
        options.reserve_connection = [limiter = config_.limiter_] {
            return limiter->reserve_connection();
        };
        options.reserve_request = [limiter = config_.limiter_] {
            return limiter->reserve_request();
        };
        session_ = std::make_shared<slick::net::HttpSession>(detail::origin(config_, false), std::move(options));
    }
};
client::client(client_config config) : impl_(std::make_shared<impl>(std::move(config))) {}
static void validate_wire(const wire_request& w) {
    if (w.stream_) {
        throw std::invalid_argument("Use a streaming subscription for streaming endpoints");
    }
    if (w.target_.find('{') != std::string::npos) {
        throw std::invalid_argument("Unresolved path parameter");
    }
    if (!w.body_.empty()) {
        detail::validate_body(json::parse(w.body_));
    }
}
static slick::net::HttpSession::Headers request_headers(const client_config& c, const wire_request& w) {
    auto result = detail::headers(c);
    result.insert(result.end(), w.headers_.begin(), w.headers_.end());
    return result;
}
slick::net::Http::Response client::send(wire_request w) const {
    validate_wire(w);
    auto headers = request_headers(impl_->config_, w);
    return impl_->session_->request(std::move(w.method_), std::move(w.target_), std::move(w.body_), std::move(headers));
}
void client::send_async(wire_request w, std::function<void(slick::net::Http::Response)> callback,
                        boost::asio::any_io_executor executor) const {
    validate_wire(w);
    auto headers = request_headers(impl_->config_, w);
    impl_->session_->async_request(std::move(w.method_), std::move(w.target_), std::move(w.body_), std::move(headers),
                                   std::move(callback), std::move(executor));
}
boost::asio::awaitable<slick::net::Http::Response> client::send_co(wire_request w) const {
    validate_wire(w);
    auto headers = request_headers(impl_->config_, w);
    return impl_->session_->co_request(std::move(w.method_), std::move(w.target_), std::move(w.body_),
                                       std::move(headers));
}
void client::post_error(std::function<void()> callback, boost::asio::any_io_executor executor) {
    boost::asio::post(executor ? executor : detail::default_executor(), [callback = std::move(callback)]() mutable {
        invoke_callback(callback);
    });
}
wire_request client::page_request(std::string url) const {
    if (url.starts_with('/')) {
        if (!url.starts_with("/v3/")) {
            throw std::invalid_argument("Pagination URL must use /v3/");
        }
    } else {
        // OANDA's Link and pages URLs name its own host. Behind an origin override they go to the override, so the
        // token still reaches only the configured origin.
        auto prefix = detail::origin(impl_->config_, false);
        if (!url.starts_with(prefix + "/v3/")) {
            prefix = default_origin(impl_->config_.environment_, false);
        }
        if (!url.starts_with(prefix + "/v3/")) {
            throw std::invalid_argument("Pagination origin differs from client origin");
        }
        url.erase(0, prefix.size());
    }
    if (url.find_first_of("\r\n#") != std::string::npos) {
        throw std::invalid_argument("Invalid pagination URL");
    }
    return {"GET", std::move(url), {}, false};
}
} // namespace oanda::v20
