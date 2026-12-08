#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <oanda/v20/client.hpp>
#include <string>
#include <vector>

struct captured_request {
    std::string method_, target_, body_, authorization_, datetime_, user_agent_;
};
struct script {
    unsigned status_ = 200;
    std::string body_ = "{}";
    std::vector<std::pair<std::string, std::string>> headers_;
    std::vector<std::string> stream_;
    std::chrono::milliseconds delay_{0}, fragment_delay_{0};
    bool close_ = false, drop_ = false;
};
class test_server {
public:
    using handler_type = std::function<script(const captured_request&)>;
    explicit test_server(handler_type handler, std::string certificate_name = {}, bool trust_certificate = true);
    ~test_server();
    std::string origin() const;
    std::vector<captured_request> requests() const;
    std::size_t connections() const;
    oanda::v20::client_config config() const;

private:
    struct impl;
    std::unique_ptr<impl> impl_;
};
