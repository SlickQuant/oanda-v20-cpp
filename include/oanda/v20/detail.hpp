#pragma once
#include <oanda/v20/types.hpp>
#include <string_view>

namespace oanda::v20::detail {
inline void append_encoded(std::string& out, std::string_view text) {
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
}
inline std::string encode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    append_encoded(out, text);
    return out;
}
inline void path(std::string& target, std::string_view placeholder, const std::string& value) {
    if (value.empty()) {
        throw std::invalid_argument("Missing path parameter " + std::string(placeholder));
    }
    const auto pos = target.find(placeholder);
    if (pos == std::string::npos) {
        throw std::invalid_argument("Unknown path parameter");
    }
    target.replace(pos, placeholder.size(), encode(value));
}
template <class T> constexpr bool is_vector = false;
template <class T, class A> constexpr bool is_vector<std::vector<T, A>> = true;
// Query text without a json round trip. Lists join with commas, as OANDA expects.
template <class T> std::string query_text(const T& v) {
    if constexpr (std::is_same_v<T, bool>) {
        return v ? "true" : "false";
    } else if constexpr (std::is_integral_v<T>) {
        return std::to_string(v);
    } else if constexpr (std::is_convertible_v<const T&, std::string_view>) {
        return std::string(std::string_view(v));
    } else if constexpr (requires { v.text_; }) {
        return v.text_;
    } else if constexpr (is_vector<T>) {
        std::string result;
        for (const auto& item : v) {
            if (!result.empty()) {
                result += ',';
            }
            result += query_text(item);
        }
        return result;
    } else {
        const json j = v;
        return j.is_string() ? j.template get<std::string>() : j.dump();
    }
}
template <class T> void required_query(std::string& target, const char* name, const T& value) {
    const auto append = [&](std::string_view text) {
        if (text.empty()) {
            throw std::invalid_argument(std::string("Missing query parameter ") + name);
        }
        target += target.find('?') == std::string::npos ? '?' : '&';
        target += name;
        target += '=';
        append_encoded(target, text);
    };
    // Strings and enum text are encoded in place; other types need their text built first.
    if constexpr (std::is_convertible_v<const T&, std::string_view>) {
        append(value);
    } else if constexpr (requires { value.text_; }) {
        append(value.text_);
    } else {
        append(query_text(value));
    }
}
template <class T> void query(std::string& target, const char* name, const field<T>& value) {
    if (value.is_null()) {
        throw std::invalid_argument(std::string("Null query parameter ") + name);
    }
    if (value) {
        required_query(target, name, *value);
    }
}
inline void header(std::vector<std::pair<std::string, std::string>>& headers, const char* name,
                   const field<std::string>& value) {
    if (value.is_null()) {
        throw std::invalid_argument("Null request header");
    }
    if (value) {
        if (value->find_first_of("\r\n") != std::string::npos) {
            throw std::invalid_argument("Invalid request header");
        }
        headers.emplace_back(name, *value);
    }
}
// Only required order fields are checked here. OANDA rejects invalid combinations server-side and
// enforces instrument precision.
inline void validate_body(const json& body) {
    if (!body.contains("order")) {
        return;
    }
    const auto& order = body.at("order");
    require_object(order);
    auto type = order.value("type", std::string{});
    if (type.empty()) {
        throw std::invalid_argument("Order type is required");
    }
    for (auto key : {"instrument", "units"}) {
        if (type == "MARKET" || type == "LIMIT" || type == "STOP" || type == "MARKET_IF_TOUCHED") {
            if (!order.contains(key) || !order.at(key).is_string() || order.at(key).get<std::string>().empty()) {
                throw std::invalid_argument(std::string("Order requires ") + key);
            }
        }
    }
}
} // namespace oanda::v20::detail
