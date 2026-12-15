#ifndef NUMSIM_CORE_LOG_LOGGER_H
#define NUMSIM_CORE_LOG_LOGGER_H

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <concepts>
#include <ctime>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Run log: JSON Lines, one header line then one record per line. Needs
/// nlohmann_json; the consumer links it, as for numsim-core/json/*.h.
namespace numsim::log {

using json = nlohmann::json;
enum class level { debug, info, warning, error };
inline constexpr std::string_view level_name[] = {"debug", "info", "warning", "error"};

struct record {
  double t; // seconds since the logger started
  level lvl;
  std::string kind;
  json fields;
};
using sink = std::function<void(record const &)>;

template <typename E>
concept log_event = requires(E const &e) {
  { E::kind } -> std::convertible_to<std::string_view>;
  { e.fields() } -> std::convertible_to<json>;
};

/// Header line; `vocabularies` maps each vocabulary the tool uses to its version.
inline json make_header(std::string tool, std::string tool_version,
                        std::map<std::string, std::string> vocabularies = {}) {
  auto now = std::time(nullptr);
  std::ostringstream ts;
  ts << std::put_time(std::gmtime(&now), "%Y-%m-%dT%H:%M:%SZ");
  vocabularies["core"] = "1.1";
  return {{"format", "numsim-log"}, {"version", "1.0"}, {"tool", std::move(tool)},
          {"tool_version", std::move(tool_version)}, {"started", ts.str()},
          {"vocabularies", std::move(vocabularies)}};
}

/// Thread-safe: emit, add_sink and set_text share one mutex. Sinks run under it, one at a time:
/// a sink must not call back into its logger or block the emitting thread, and a throwing sink
/// skips the sinks after it and propagates out of emit.
class logger {
public:
  void add_sink(sink s) {
    std::lock_guard lock(m_sink_mutex);
    m_sinks.push_back(std::move(s));
    m_has_sinks = true;
  }

  void emit(level lvl, std::string_view kind, json fields = json::object()) {
    if (fields.is_null()) fields = json::object();
    if (!fields.is_object()) throw std::invalid_argument("log fields must be an object");
    for (auto const *r : {"t", "level", "event"})
      if (fields.contains(r)) throw std::invalid_argument(std::string("reserved log field: ") + r);
    std::lock_guard lock(m_sink_mutex);
    record rec{std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count(), lvl,
               std::string(kind), std::move(fields)};
    for (auto &s : m_sinks) s(rec);
  }
  /// An event with a `severity` member is logged at that level, others at info.
  template <log_event E> void emit(E const &e) {
    if (!m_has_sinks) return;
    if constexpr (requires { { e.severity } -> std::convertible_to<level>; })
      emit(e.severity, E::kind, e.fields());
    else
      emit(level::info, E::kind, e.fields());
  }
  template <log_event E> void emit(E const &e, level lvl) {
    if (m_has_sinks) emit(lvl, E::kind, e.fields());
  }

  /// Per-kind formatter used by the text sink of this logger.
  void set_text(std::string kind, std::function<std::string(record const &)> f) {
    std::lock_guard lock(m_sink_mutex);
    m_text[std::move(kind)] = std::move(f);
  }
  /// Readable lines: "level kind key=value ...", or the kind's formatter.
  sink text(std::ostream &os) {
    return [this, &os](record const &r) {
      std::string line;
      if (auto it = m_text.find(r.kind); it != m_text.end()) {
        line = it->second(r);
      } else {
        line = std::string(level_name[static_cast<int>(r.lvl)]) + " " + r.kind;
        for (auto const &[k, v] : r.fields.items())
          line += " " + k + "=" + (v.is_string() ? v.get<std::string>() : v.dump());
      }
      os << line << '\n';
    };
  }

  /// Truncates `path` (one run per file), writes the header, then one flushed line per record.
  /// A failed write is reported once on stderr; the sink never throws.
  static sink jsonl_file(std::string const &path, json const &header) {
    auto out = std::make_shared<std::ofstream>(path, std::ios::trunc);
    if (!*out) throw std::runtime_error("cannot open log file " + path);
    auto mtx = std::make_shared<std::mutex>();
    auto reported = std::make_shared<bool>(false);
    auto write = [out, mtx, reported, path](json const &j) {
      auto s = j.dump(-1, ' ', false, json::error_handler_t::replace);
      std::lock_guard lock(*mtx);
      *out << s << '\n' << std::flush;
      if (!*out && !*reported) {
        *reported = true;
        std::cerr << "numsim-log: writing " << path << " failed\n";
      }
    };
    write(header);
    return [write](record const &r) {
      json j = r.fields;
      j["t"] = r.t;
      j["level"] = level_name[static_cast<int>(r.lvl)];
      j["event"] = r.kind;
      write(j);
    };
  }

private:
  std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
  std::mutex m_sink_mutex;
  std::vector<sink> m_sinks;
  std::map<std::string, std::function<std::string(record const &)>> m_text;
  std::atomic<bool> m_has_sinks{false};
};

/// Passes records of `kinds` at most once per `interval` per kind; all other records pass
/// unchanged. The latest record held back is sent before the next record of another kind,
/// or is replaced by the next one of its kind. A throttled record with `fraction` >= 1 always
/// passes. `now` is injectable for tests.
inline sink throttle(sink inner, std::chrono::steady_clock::duration interval,
                     std::set<std::string, std::less<>> kinds = {"progress"},
                     std::function<std::chrono::steady_clock::time_point()> now = [] {
                       return std::chrono::steady_clock::now();
                     }) {
  struct slot {
    std::optional<std::chrono::steady_clock::time_point> last;
    std::optional<record> held;
  };
  struct state {
    std::mutex mtx;
    std::map<std::string, slot, std::less<>> slots;
  };
  auto st = std::make_shared<state>();
  return [=, inner = std::move(inner), kinds = std::move(kinds), now = std::move(now)](record const &r) {
    std::lock_guard lock(st->mtx);
    if (!kinds.contains(r.kind)) {
      for (auto &[k, sl] : st->slots)
        if (sl.held) {
          auto h = std::move(*sl.held);
          sl.held.reset();
          sl.last = now();
          inner(h);
        }
      inner(r);
      return;
    }
    auto &sl = st->slots[r.kind];
    auto t = now();
    bool done = r.fields.contains("fraction") && r.fields["fraction"].is_number() &&
                r.fields["fraction"].get<double>() >= 1.0;
    if (done || !sl.last || t - *sl.last >= interval) {
      sl.held.reset();
      sl.last = t;
      inner(r);
    } else {
      sl.held = r;
    }
  };
}

/// The `core` vocabulary 1.1 (schema/core-1.1.schema.json).
namespace core {
struct message {
  static constexpr std::string_view kind = "message";
  std::string text;
  json fields() const { return {{"text", text}}; }
};
struct diagnostic {
  static constexpr std::string_view kind = "diagnostic";
  level severity;
  std::string code, message, path;
  json fields() const {
    json j{{"severity", level_name[static_cast<int>(severity)]}, {"code", code}, {"message", message}};
    if (!path.empty()) j["path"] = path;
    return j;
  }
};
struct progress {
  static constexpr std::string_view kind = "progress";
  double fraction;
  std::string text;
  json fields() const {
    json j{{"fraction", fraction}};
    if (!text.empty()) j["text"] = text;
    return j;
  }
};
/// Start, end or failure of a named pipeline stage; `extra` members are merged into the record.
struct stage {
  static constexpr std::string_view kind = "stage";
  std::string name, phase; // "begin", "end" or "fail"
  json extra = json::object();
  json fields() const {
    if (phase != "begin" && phase != "end" && phase != "fail")
      throw std::invalid_argument("stage phase must be begin, end or fail: " + phase);
    json j = extra.is_object() ? extra : json::object();
    for (auto const *r : {"name", "phase", "t", "level", "event"})
      if (j.contains(r)) throw std::invalid_argument(std::string("reserved stage field: ") + r);
    j["name"] = name;
    j["phase"] = phase;
    return j;
  }
};
struct stop {
  static constexpr std::string_view kind = "stop";
  std::string reason;
  std::optional<double> reached, target;
  json fields() const {
    json j{{"reason", reason}};
    if (reached) j["reached"] = *reached;
    if (target) j["target"] = *target;
    return j;
  }
};
struct result {
  static constexpr std::string_view kind = "result";
  json values;
  json fields() const { return {{"values", values}}; }
};

/// Emits stage begin now, and end (or fail when destroyed by an exception) on scope exit.
class scoped_stage {
public:
  scoped_stage(logger &lg, std::string name, json extra = json::object())
      : m_lg(lg), m_name(std::move(name)), m_uncaught(std::uncaught_exceptions()) {
    m_lg.emit(stage{m_name, "begin", std::move(extra)});
  }
  scoped_stage(scoped_stage const &) = delete;
  scoped_stage &operator=(scoped_stage const &) = delete;
  ~scoped_stage() {
    try {
      m_lg.emit(stage{m_name, std::uncaught_exceptions() > m_uncaught ? "fail" : "end"});
    } catch (...) {
    }
  }

private:
  logger &m_lg;
  std::string m_name;
  int m_uncaught;
};
} // namespace core
} // namespace numsim::log

#endif
