# oanda-v20-cpp

C++20 client for OANDA's v20 REST and streaming APIs, using [slick-net](https://github.com/SlickQuant/slick-net) for networking. OANDA v20 uses `/v3` endpoint paths.

The SDK provides typed requests and responses, blocking calls, asynchronous callbacks, C++20 coroutines, and pricing/transaction subscriptions. Practice is the default environment, so a live account needs `environment::live`.

## Build

Requirements: CMake 3.25+, a C++20 compiler, nlohmann/json, and slick-net 4.3+ (its `HttpSession` carries the keep-alive REST connection). Tests also require GoogleTest. Boost and OpenSSL are dependencies of slick-net. If no installed slick-net 4.3+ is found, CMake fetches the `v4.3.0` tag from GitHub, and `cmake --install` then installs it next to the SDK.

```powershell
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=D:/repo/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix ./out/install
```

Consumers use:

```cmake
find_package(oanda-v20-cpp CONFIG REQUIRED)
target_link_libraries(my-app PRIVATE oanda-v20-cpp::oanda-v20-cpp)
```

GitHub releases also carry prebuilt install trees for Linux x64, macOS arm64, and Windows x64 (Debug and Release, with the Debug library named `oanda-v20-cppd`). Add one to `CMAKE_PREFIX_PATH`. slick-net 4.3+, nlohmann/json, Boost, and OpenSSL still have to be installed.

To prebuild the pinned SlickQuant dependencies once instead of fetching them in each build tree (CI does this), install `boost-asio`, `boost-beast`, `boost-context`,
`openssl`, `nlohmann-json`, and `gtest` through vcpkg, then run:

```powershell
python tools/bootstrap_dependencies.py --vcpkg D:/repo/vcpkg --triplet x64-windows --config Release
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=D:/repo/vcpkg/scripts/buildsystems/vcpkg.cmake -DCMAKE_PREFIX_PATH="$PWD/out/dependencies/install"
```

The bootstrap tool checks out pinned SlickQuant dependencies and installs them under
`out/dependencies/install`. It requires Git and CMake on `PATH`. Use `x64-linux`, `arm64-osx`, or `x64-osx` as appropriate on other systems.

## Requests

```cpp
#include <oanda/v20/client.hpp>
using namespace oanda::v20;

client_config config;
config.token_ = access_token;
client sdk(config);
auto result = sdk.get_account_summary({.account_id_ = account_id});
if (result) {
    const auto& account = result.value().body_.account_;
    if (account && account->balance_) {
        std::cout << *account->balance_ << '\n';
    }
} else {
    const auto& error = result.error();
    std::cerr << error.message_ << '\n';
}
```

Build requests with designated initializers. Members follow OANDA's parameter order, so positional braces could silently shift if a regenerated specification reorders them.

Each named REST method also has `async_` and `co_` forms. Callback methods accept a request, callback, and optional Boost.Asio executor. An exception thrown by a callback is caught and dropped. Coroutine methods return `boost::asio::awaitable<result<response_type>>`. Keep caller-owned executors running until completion. Blocking and callback requests run on the transport service; coroutine completions resume on the awaiting executor.

`result<T>` is `[[nodiscard]]` and contains a typed response plus HTTP metadata, or an error identifying validation, transport, HTTP/API, or decoding failure. Errors retain the raw body and parsed JSON, including rejection transactions. Response headers are available through `metadata.header("RequestID")`, `metadata.header("Link")`, and other names, case-insensitively. `oanda::v20::sdk_version` holds the SDK version, which is also sent in the User-Agent.

Decimal quantities, identifiers, and timestamps remain strings. `field<T>` distinguishes an omitted field (`reset()`), explicit JSON null (`field = nullptr`), and a value. Inspect values with `if (field)`, `*field`, or `field->member`. This distinction matters when cancelling dependent trade orders.

Enums accept typed constants such as `time_in_force_value::fok` and retain unknown server strings. Orders, order requests, and transactions expose a `.value_` variant. Unknown variants retain their full JSON; known model objects retain unknown fields in `.extra_`, which stays null when there are none.

```cpp
market_order_request order;
order.instrument_ = "EUR_USD";
order.units_ = "1";
order.time_in_force_ = time_in_force_value::fok;
create_order_request request;
request.account_id_ = account_id;
request.body_.order_ = order_request{order};
// This submits an order to the selected environment when called:
// auto result = sdk.create_order(request);
```

The SDK checks required path and query parameters plus basic order shape. OANDA enforces the rest: account permissions, instrument precision, order constraints, and supported combinations.

## Streams

Include `<oanda/v20/stream.hpp>`, construct `stream::pricing(...)` or `stream::transactions(...)`, then call `open()`. The returned handle owns the subscription; `close()` cancels it and destroying the handle closes it. `examples/streams.cpp` shows both subscriptions.

Callbacks are serialized per stream, and heartbeats arrive as typed events. The decoder handles records split across reads and several records in one read, with a 1 MiB default limit per record. A malformed, incomplete, or oversized record ends the subscription, and so does an exception from a consumer callback; both reach the error callback. Stream HTTP errors keep the status, headers, and up to 64 KiB of the response body.

Closing is asynchronous, so keep any state your callbacks reference alive through the disconnect callback. A subscription can be reopened after disconnect. Calling `open()` while a close is still settling reconnects when the disconnect arrives; a `close()` after that cancels it. Opening past the active stream limit reports `error_kind::validation`, then a disconnect. Nothing reconnects or deduplicates transactions for you. To keep transaction continuity, hold on to the last processed transaction ID, fetch transactions since that ID when you restart, and reconcile the IDs. OANDA samples pricing streams, so they are not a complete tick feed.

## Connections and request handling

Each client serializes requests over one persistent HTTP/1.1 session, so `client` is move-only. Requests are never automatically replayed, even after an idle connection closes. An order request that loses its response has an uncertain outcome; reconcile account transactions before deciding what to submit next.

Clients and streams share a process-wide limiter by default: 500 ms between new connections, 10 ms between REST requests, and at most 20 active streams. Supply a shared `rate_limiter` to customize these settings. OANDA's limits apply to the public IP, so applications in other processes must coordinate too. Queue/pacing time is separate from network deadlines.

HTTP redirects are not followed. Pagination is explicit: pass `metadata.next_page_url()`, the `rel="next"` URL from `Link`, or a transaction `pages` URL to `get_page<response_type>(url)`. URLs on the configured origin and OANDA's own are both accepted, and either one is sent to the configured origin, so `Link` URLs work behind an override. Client-assigned identifiers such as `@my-order` are encoded as path segments.

TLS uses slick-net's certificate and hostname verification. Endpoint overrides for proxies and offline tests must be `https://` origins. Plain `http://` sends the token unencrypted, so it needs `allow_insecure_origin_`. The SDK does not shut down slick-net's global services.

## Coverage and maintenance

`spec/coverage.json` lists all endpoint bindings, including both streams. It also carries extra routes from OANDA's original specification, whose availability can depend on account permissions. Every current public route is covered: accounts, orders, trades, positions, transactions, pricing, candles, and books.

The checked-in OpenAPI snapshot is supplemented by normalized definition pages from the current documentation and corrections in `tools/generate.py`. Schema sources and retrieval details are in `spec/`. Generation requires Python and clang-format 20.1.8 (`pip install clang-format==20.1.8`). Regenerate offline with `python tools/generate.py`; verify reproducibility with `python tools/generate.py --check`. Updating documentation snapshots is a separate maintainer action using `tools/refresh_definitions.py` (requires beautifulsoup4).

Examples read `OANDA_TOKEN` and, for streams, `OANDA_ACCOUNT_ID`. They use Practice and only make read-only requests. The offline tests need no credentials; smoke testing against the live service is optional and stays out of the default suite.

References: [development guide](https://developer.oanda.com/rest-live-v20/development-guide/), [best practices](https://developer.oanda.com/rest-live-v20/best-practices/), [official OpenAPI specification](https://github.com/oanda/v20-openapi).
