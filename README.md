# numsim-core


## Building

```sh
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

| Option | Default |
|---|---|
| `NUMSIM_CORE_BUILD_TESTS` | ON if top level (each test also runs under ASan+UBSan, `NUMSIM_SANITIZER_TESTS`) |
| `NUMSIM_CORE_BUILD_EXAMPLES` | ON if top level |
| `NUMSIM_CORE_INSTALL` | ON |

CMake helpers come from [numsim-cmake](https://github.com/NumSim-Stack/numsim-cmake).
The library lives in `namespace numsim::core`; `numsim_core` remains as an alias.
Toolchain: C++23 with `std::expected`, i.e. GCC ≥ 13 or Clang ≥ 19.

## JSON input (`numsim-core::json`)

`#include <numsim-core/json/json_parameter_converter.h>` and link
`numsim-core::json`. `json_to_parameters(json, schema, params[, registry], options)`
fills a `parameter_handler` from a JSON object and validates it against an
`input_parameter_controller` schema.

- numsim-core does not bring a JSON library: link one yourself
  (e.g. `nlohmann_json::nlohmann_json`). `json_adapter<JsonType>` fits
  nlohmann::json; specialise it for another library.
- Numbers are checked: a fraction, a negative value for an unsigned type, or
  a value out of range is an error. Lists must be JSON arrays.
- Every input error is a `json_conversion_error` (an `std::invalid_argument`)
  whose `path()` names the place in the document, e.g. `materials[1].poisson`.
- Keys not in the schema warn by default (`unknown_key_policy::error` for strict
  input); `options.on_warning` collects warnings instead of printing them.
- `json_reader_registry::add<T>(fn)` adds a reader for a type,
  `add_for_key<T>(key, fn)` one for a single parameter.

## Run log (`numsim-log`)

`#include <numsim-core/log/logger.h>`: a thin logger on `nlohmann::json`
(header-only; the consumer links nlohmann_json, as for `json/*.h`).

```cpp
numsim::log::logger lg;
lg.add_sink(numsim::log::logger::jsonl_file("run.jsonl", numsim::log::make_header("tool", "1.0", {{"mytool", "1.0"}})));
lg.add_sink(lg.text(std::cerr));
lg.emit(numsim::log::core::message{"started"});
lg.emit(level::info, "mytool.step", {{"n", 3}});
```

A file holds one run: one header line (`format`, `version`, `tool`,
`tool_version`, `started`, `vocabularies`), then one record per line (`t`
seconds since start, `level`, `event`, plus the fields). Each record is
flushed, and writes are mutex-guarded. `emit` is thread-safe; sinks run under the logger's mutex, so they must not
re-enter it or block. `core::scoped_stage` emits stage begin and end (or fail). Pipelines emit
into the logger; the application only chooses sinks, e.g. wraps one in
`throttle(sink, interval, kinds = {"progress"})` to rate-limit progress (the latest held-back record is sent before the next
other record; fraction >= 1 always passes). `t`, `level` and `event` are reserved
field names. Any type with `static constexpr kind` and `json fields() const`
(`log_event`) can be emitted; `set_text(kind, fn)` sets a readable format.
There is no reader: consumers parse the lines.

Vocabularies: a vocabulary is a set of event kinds with fields, named
`<vocabulary>-<major.minor>`. `core` 1.1 (`message`, `diagnostic`, `progress`,
`stage`, `stop`, `result`; `schema/core-1.1.schema.json`) lives here, the envelope in
`schema/numsim-log-1.0.schema.json`. Each tool owns the schemas of its own
vocabulary in its own repo and lists the versions in the header. A minor
version only adds fields or kinds; a major version may change them. Readers
check the envelope major and the major of each vocabulary they interpret, and
show unknown kinds generically.
