# Schema inputs

`oanda-v20.json` is OANDA's Swagger 2.0 specification, retrieved from
https://raw.githubusercontent.com/oanda/v20-openapi/master/json/v20.json on December 5, 2026.
The upstream Git blob ID is `0c3641840f67c3e77303ac8dd43c943b7dc49569`.
OANDA's accompanying MIT license is retained in `LICENSE.txt`.

`documented-definitions.json` records normalized field types and enums from the
published definition pages. It includes its retrieval date and source URLs.
The documentation is newer than parts of the Swagger specification.

`tools/generate.py` overlays the documented definitions and applies these endpoint
corrections:

- Account-specific candles include the account ID and have a distinct method name.
- Order-book and position-book endpoints receive missing operation names.
- Latest candles are added to account pricing.
- The price-range instrument parameter is a query parameter.
- Polling account changes requires the previous transaction ID.
- Pricing streams expose `includeHomeConversions`.
- Dependent orders include guaranteed stop-loss details.
- Missing guaranteed stop-loss types are supplied when absent from older inputs.
- Numeric liquidity uses the JSON number type described by the documentation.

`coverage.json` is the endpoint manifest. Offline tests check every route and method,
plus serialization and response decoding. Extra endpoints from the original Swagger
input stay available without appearing in public navigation.

Generation does not download anything. Review source snapshot updates and run
the contract tests before accepting regenerated output.
