#ifndef NUMSIM_CORE_LOG_LOGGER_H
#define NUMSIM_CORE_LOG_LOGGER_H

#include <nlohmann/json.hpp>

#include <chrono>
#include <concepts>
#include <ctime>
#include <fstream>
#include <functional>
#include <iomanip>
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
  vocabularies.insert({"core", "1.1"});
  return {{"format", "numsim-log"}, {"version", "1.0"}, {"tool", std::move(tool)},
          {"tool_version", std::move(tool_version)}, {"started", ts.str()},
          {"vocabularies", std::move(vocabularies)}};
}

/// Thread-safe: emit and add_sink share a mutex, so sinks run one at a time.
/// A sink must not call back into the logger it is attached to.
class logger {
public:
  void add_sink(sink s) {
    std::lock_guard lock(m_sink_mutex);
    m_sinks.push_back(std::move(s));
  }

  void emit(level lvl, std::string_view kind, json fields = json::object()) {
    if (fields.is_null()) fields = json::object();
    if (!fields.is_object()) throw std::invalid_argument("log fields must be an object");
    for (auto const *r : {"t", "level", "event"})
      if (fields.contains(r)) throw std::invalid_argument(std::string("reserved log field: ") + r);
    record rec{std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count(), lvl,
               std::string(kind), std::move(fields)};
    std::lock_guard lock(m_sink_mutex);
    for (auto &s : m_sinks) s(rec);
  }
  /// An event with a `severity` member is logged at that level, others at info.
  template <log_event E> void emit(E const &e) {
    if constexpr (requires { { e.severity } -> std::convertible_to<level>; })
      emit(e.severity, E::kind, e.fields());
    else
      emit(level::info, E::kind, e.fields());
  }
  template <log_event E> void emit(E const &e, level lvl) { emit(lvl, E::kind, e.fields()); }

  /// Per-kind formatter used by the text sink of this logger.
  void set_text(std::string kind, std::function<std::string(record const &)> f) {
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
      std::lock_guard lock(m_text_mutex);
      os << line << '\n';
    };
  }

  /// Truncates `path` (one run per file), writes the header, then one flushed line per record.
  static sink jsonl_file(std::string const &path, json const &header) {
    auto out = std::make_shared<std::ofstream>(path, std::ios::trunc);
    if (!*out) throw std::runtime_error("cannot open log file " + path);
    auto mtx = std::make_shared<std::mutex>();
    auto write = [out, mtx](json const &j) {
      auto s = j.dump(-1, ' ', false, json::error_handler_t::replace);
      std::lock_guard lock(*mtx);
      *out << s << '\n' << std::flush;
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
  std::mutex m_text_mutex;
};

/// Passes records of `kinds` at most once per `interval` and all other records
/// unchanged. `now` is injectable for tests.
inline sink throttle(sink inner, std::chrono::steady_clock::duration interval,
                     std::set<std::string, std::less<>> kinds = {"progress"},
                     std::function<std::chrono::steady_clock::time_point()> now = [] {
                       return std::chrono::steady_clock::now();
                     }) {
  struct state {
    std::mutex mtx;
    std::optional<std::chrono::steady_clock::time_point> last;
  };
  auto st = std::make_shared<state>();
  return [=, inner = std::move(inner), kinds = std::move(kinds), now = std::move(now)](record const &r) {
    if (kinds.contains(r.kind)) {
      std::lock_guard lock(st->mtx);
      auto t = now();
      if (st->last && t - *st->last < interval) return;
      st->last = t;
    }
    inner(r);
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
/// Start or end of a named pipeline stage; `extra` members are merged into the record.
struct stage {
  static constexpr std::string_view kind = "stage";
  std::string name, phase; // phase: "begin" or "end"
  json extra = json::object();
  json fields() const {
    json j = extra.is_object() ? extra : json::object();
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
} // namespace core
} // namespace numsim::log

#endif
