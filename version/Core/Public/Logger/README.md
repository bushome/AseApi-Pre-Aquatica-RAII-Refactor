# Logging dependencies

The public SDK includes headers and licenses for [spdlog v1.17.0](https://github.com/gabime/spdlog/tree/v1.17.0) and [fmt 12.2.1](https://github.com/fmtlib/fmt/tree/12.2.1). The SDK enables external fmt in spdlog and uses fmt's header-only mode. The spdlog logger uses the fmt 12.2 format-string accessor. The API and plugins must use the same SDK headers and logging configuration.

Rebuild plugins against this SDK and the matching import library. Enable /utf-8 in MSVC plugin builds for fmt's Unicode support. The versioned sink export keeps a plugin built against the older spdlog sink layout from loading against this API.
