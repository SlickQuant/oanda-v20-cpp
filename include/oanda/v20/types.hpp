#pragma once
#include <algorithm>
#include <concepts>
#include <cstdint>
#include <initializer_list>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace oanda::v20 {
using json = nlohmann::json;
template <class E> std::string enum_text(E);

// Known enum constants are convenient for requests; strings preserve new server values.
template <class E> struct enum_value {
    std::string text_;
    enum_value() = default;
    enum_value(E v) : text_(enum_text(v)) {}
    enum_value(std::string v) : text_(std::move(v)) {}
    enum_value(const char* v) : text_(v) {}
    friend bool operator==(const enum_value&, const enum_value&) = default;
    friend void to_json(json& j, const enum_value& v) {
        j = v.text_;
    }
    friend void from_json(const json& j, enum_value& v) {
        v.text_ = j.get<std::string>();
    }
};

// Three states: omitted, explicitly null, and present with a value.
template <class T> class field {
    bool present_ = false;
    std::optional<T> value_;

public:
    field() = default;
    field(std::nullptr_t) : present_(true) {}
    template <class U>
        requires(!std::same_as<std::remove_cvref_t<U>, field> && std::constructible_from<T, U>)
    field(U&& v) : present_(true), value_(std::in_place, std::forward<U>(v)) {}
    template <class U>
        requires(!std::same_as<std::remove_cvref_t<U>, field> && std::constructible_from<T, U>)
    field& operator=(U&& v) {
        value_.emplace(std::forward<U>(v));
        present_ = true;
        return *this;
    }
    field& operator=(std::nullptr_t) {
        value_.reset();
        present_ = true;
        return *this;
    }
    bool present() const noexcept {
        return present_;
    }
    bool is_null() const noexcept {
        return present_ && !value_;
    }
    explicit operator bool() const noexcept {
        return value_.has_value();
    }
    T& value() {
        return value_.value();
    }
    const T& value() const {
        return value_.value();
    }
    T& operator*() {
        return value();
    }
    const T& operator*() const {
        return value();
    }
    T* operator->() {
        return &value();
    }
    const T* operator->() const {
        return &value();
    }
    void reset() {
        present_ = false;
        value_.reset();
    }
};
inline void require_object(const json& j) {
    if (!j.is_object()) {
        throw std::invalid_argument("Expected a JSON object");
    }
}
// erase_absent is needed only when j started from extra_ keys, which may shadow an absent field.
template <class T> void write_field(json& j, const char* name, const field<T>& v, bool erase_absent) {
    if (v.present()) {
        if (v) {
            j[name] = *v;
        } else {
            j[name] = nullptr;
        }
    } else if (erase_absent) {
        j.erase(name);
    }
}
// Returns whether j has the key, so from_json can skip read_extra when every key is a declared field.
template <class T> bool read_field(const json& j, const char* name, field<T>& v) {
    const auto it = j.find(name);
    if (it == j.end()) {
        v.reset();
        return false;
    }
    if (it->is_null()) {
        v = nullptr;
    } else {
        v = it->template get<T>();
    }
    return true;
}
// Copies only the keys that are not declared fields. known is how many declared keys j has, so the usual
// all-declared case leaves extra null without scanning or copying.
inline void read_extra(const json& j, std::size_t known, std::initializer_list<std::string_view> names, json& extra) {
    extra = nullptr;
    if (known == j.size()) {
        return;
    }
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (std::find(names.begin(), names.end(), it.key()) == names.end()) {
            extra[it.key()] = *it;
        }
    }
}
struct unknown_object {
    json raw_ = json::object();
};
inline void to_json(json& j, const unknown_object& v) {
    j = v.raw_;
}
inline void from_json(const json& j, unknown_object& v) {
    require_object(j);
    v.raw_ = j;
}
} // namespace oanda::v20
