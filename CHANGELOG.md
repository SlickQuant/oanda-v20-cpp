# [v0.1.0] - 2026-12-07

First release. A C++20 client for OANDA's v20 REST and streaming APIs, built on slick-net.

## Added

- `client` with a typed method for every current public v20 route (accounts, orders, trades, positions, transactions, pricing, candles, books), plus extra routes from OANDA's original specification. Each method has a blocking form, an `async_` callback form and a `co_` coroutine form.
- Models generated from OANDA's OpenAPI specification and documentation. Decimals, IDs and timestamps stay strings. `field<T>` tells an omitted field from an explicit null. Unknown enum values, variant types and object fields round-trip unchanged.
- `result<T>` is `[[nodiscard]]` and holds the typed response and HTTP metadata (status, case-insensitive headers), or an `error` tagged as validation, transport, HTTP/API or decoding, with the raw and parsed body.
- `stream::pricing` and `stream::transactions` with typed events and heartbeats. Callbacks are serialized, records are framed across reads (1 MiB default limit per record), and HTTP errors keep up to 64 KiB of body. Destroying a stream closes it and still delivers its disconnect callback. `open()` during a close reconnects after the disconnect.
- One persistent HTTP/1.1 session per client, so `client` is move-only. Requests are never replayed, so an order whose response is lost is never sent twice.
- A lock-free `rate_limiter`, shared process-wide by default: 500 ms between connections, 10 ms between requests, at most 20 active streams.
- Practice is the default environment. Required parameters and basic order shape are checked locally. Pagination is explicit: `get_page<T>(url)` takes a `Link` or `pages` URL, on the configured origin or OANDA's own, and sends it to the configured origin. Redirects are not followed. Endpoint overrides must be `https://` unless `allow_insecure_origin_` is set. `client_config` sets the timeout (30 s), the response limit (16 MiB) and `Accept-Datetime-Format`.
- CMake package `oanda-v20-cpp` with target `oanda-v20-cpp::oanda-v20-cpp`. Needs nlohmann/json and slick-net 4.3.1+, which is fetched from GitHub when not installed. `oanda::v20::sdk_version` holds the SDK version. Debug builds get a `d` suffix. Releases attach install trees for Linux x64, macOS arm64 and Windows x64.
- `tools/generate.py` regenerates the bindings offline from `spec/`, and `--check` verifies they match. Read-only examples cover REST and both streams.
