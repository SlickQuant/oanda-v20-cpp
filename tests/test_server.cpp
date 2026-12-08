#include "test_server.hpp"
#include <atomic>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <mutex>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <slick/net/tls.hpp>
#include <sstream>
#include <thread>

namespace asio = boost::asio;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;
struct test_server::impl {
    asio::io_context io_;
    tcp::acceptor acceptor_{io_, {asio::ip::make_address("127.0.0.1"), 0}};
    handler_type handler_;
    asio::ssl::context tls_{asio::ssl::context::tls_server};
    bool use_tls_ = false;
    mutable std::mutex mutex_;
    std::vector<captured_request> captured_;
    std::atomic<std::size_t> connections_{0};
    std::thread thread_;
    explicit impl(handler_type h, std::string certificate_name, bool trust)
        : handler_(std::move(h)), use_tls_(!certificate_name.empty()) {
        if (use_tls_) {
            std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_EC_gen("P-256"), EVP_PKEY_free);
            std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
            if (!key || !cert) {
                throw std::runtime_error("Cannot create test certificate");
            }
            X509_set_version(cert.get(), 2);
            ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
            X509_gmtime_adj(X509_getm_notBefore(cert.get()), -3600);
            X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600);
            X509_set_pubkey(cert.get(), key.get());
            // The shared trust store looks issuers up by name, so each server needs a name of its own.
            static std::atomic<unsigned> serial{0};
            const auto subject = "SDK test " + std::to_string(++serial);
            auto name = X509_get_subject_name(cert.get());
            X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                       reinterpret_cast<const unsigned char*>(subject.c_str()), -1, -1, 0);
            X509_set_issuer_name(cert.get(), name);
            X509V3_CTX v3;
            X509V3_set_ctx_nodb(&v3);
            X509V3_set_ctx(&v3, cert.get(), cert.get(), nullptr, nullptr, 0);
            std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> san(
                X509V3_EXT_conf_nid(nullptr, &v3, NID_subject_alt_name, certificate_name.c_str()), X509_EXTENSION_free);
            if (!san || !X509_add_ext(cert.get(), san.get(), -1) || !X509_sign(cert.get(), key.get(), EVP_sha256())) {
                throw std::runtime_error("Cannot sign test certificate");
            }
            if (!SSL_CTX_use_certificate(tls_.native_handle(), cert.get()) ||
                !SSL_CTX_use_PrivateKey(tls_.native_handle(), key.get())) {
                throw std::runtime_error("Cannot install test certificate");
            }
            if (trust &&
                !X509_STORE_add_cert(SSL_CTX_get_cert_store(slick::net::tls_context().native_handle()), cert.get())) {
                throw std::runtime_error("Cannot trust test certificate");
            }
        }
        asio::co_spawn(io_, accept(), asio::detached);
        thread_ = std::thread([this] {
            io_.run();
        });
    }
    ~impl() {
        io_.stop();
        thread_.join();
    }
    asio::awaitable<void> accept() {
        for (;;) {
            auto socket = co_await acceptor_.async_accept(asio::use_awaitable);
            ++connections_;
            if (use_tls_) {
                asio::co_spawn(io_, serve_tls(std::move(socket)), [](std::exception_ptr) {});
            } else {
                asio::co_spawn(io_, serve(std::move(socket)), [](std::exception_ptr) {});
            }
        }
    }
    asio::awaitable<void> serve_tls(tcp::socket socket) {
        asio::ssl::stream<tcp::socket> stream(std::move(socket), tls_);
        co_await stream.async_handshake(asio::ssl::stream_base::server, asio::use_awaitable);
        co_await serve(std::move(stream));
    }
    template <class Transport> asio::awaitable<void> serve(Transport socket) {
        boost::beast::flat_buffer buffer;
        for (;;) {
            http::request<http::string_body> request;
            co_await http::async_read(socket, buffer, request, asio::use_awaitable);
            captured_request r{std::string(request.method_string()),
                               std::string(request.target()),
                               request.body(),
                               std::string(request[http::field::authorization]),
                               std::string(request["Accept-Datetime-Format"]),
                               std::string(request[http::field::user_agent])};
            {
                std::lock_guard lock(mutex_);
                captured_.push_back(r);
            }
            auto script = handler_(r);
            if (script.drop_) {
                co_return;
            }
            asio::steady_timer timer(io_);
            if (script.delay_.count()) {
                timer.expires_after(script.delay_);
                co_await timer.async_wait(asio::use_awaitable);
            }
            if (!script.stream_.empty()) {
                std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nTransfer-Encoding: "
                                   "chunked\r\nRequestID: stream-id\r\n\r\n";
                co_await asio::async_write(socket, asio::buffer(head), asio::use_awaitable);
                for (const auto& piece : script.stream_) {
                    std::ostringstream size;
                    size << std::hex << piece.size();
                    auto chunk = size.str() + "\r\n" + piece + "\r\n";
                    co_await asio::async_write(socket, asio::buffer(chunk), asio::use_awaitable);
                    if (script.fragment_delay_.count()) {
                        timer.expires_after(script.fragment_delay_);
                        co_await timer.async_wait(asio::use_awaitable);
                    }
                }
                std::string end = "0\r\n\r\n";
                co_await asio::async_write(socket, asio::buffer(end), asio::use_awaitable);
                co_return;
            }
            http::response<http::string_body> response{static_cast<http::status>(script.status_), 11};
            response.set(http::field::content_type, "application/json");
            for (const auto& [key, value] : script.headers_) {
                response.set(key, value);
            }
            response.body() = script.body_;
            response.keep_alive(!script.close_);
            response.prepare_payload();
            co_await http::async_write(socket, response, asio::use_awaitable);
            if (script.close_) {
                co_return;
            }
        }
    }
};
test_server::test_server(handler_type h, std::string name, bool trust)
    : impl_(std::make_unique<impl>(std::move(h), std::move(name), trust)) {}
test_server::~test_server() = default;
std::string test_server::origin() const {
    return std::string(impl_->use_tls_ ? "https" : "http") +
           "://127.0.0.1:" + std::to_string(impl_->acceptor_.local_endpoint().port());
}
std::vector<captured_request> test_server::requests() const {
    std::lock_guard lock(impl_->mutex_);
    return impl_->captured_;
}
std::size_t test_server::connections() const {
    return impl_->connections_.load();
}
oanda::v20::client_config test_server::config() const {
    oanda::v20::client_config c;
    c.token_ = "test-token";
    c.rest_origin_ = origin();
    c.stream_origin_ = origin();
    c.allow_insecure_origin_ = true;
    c.limiter_ = std::make_shared<oanda::v20::rate_limiter>(std::chrono::milliseconds(0), std::chrono::milliseconds(0));
    return c;
}
