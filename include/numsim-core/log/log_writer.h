#ifndef NUMSIM_CORE_LOG_LOG_WRITER_H
#define NUMSIM_CORE_LOG_LOG_WRITER_H

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

/// numsim-log 1.0: a JSON Lines run log (schema/numsim-log-1.0.schema.json).
/// No JSON library needed; each record is one line, flushed on write.
namespace numsim::log {

inline constexpr std::string_view format_version = "1.0";

enum class level { debug, info, warning, error };

inline constexpr std::string_view to_string(level l) {
  switch (l) {
  case level::debug: return "debug";
  case level::info: return "info";
  case level::warning: return "warning";
  default: return "error";
  }
}

using value = std::variant<bool, std::int64_t, double, std::string>;

struct field {
  std::string name;
  value v;
  field(std::string n, bool x) : name(std::move(n)), v(x) {}
  field(std::string n, int x) : name(std::move(n)), v(std::int64_t{x}) {}
  field(std::string n, long x) : name(std::move(n)), v(std::int64_t{x}) {}
  field(std::string n, long long x) : name(std::move(n)), v(std::int64_t{x}) {}
  field(std::string n, unsigned long x) : name(std::move(n)), v(static_cast<std::int64_t>(x)) {}
  field(std::string n, double x) : name(std::move(n)), v(x) {}
  field(std::string n, std::string x) : name(std::move(n)), v(std::move(x)) {}
  field(std::string n, char const *x) : name(std::move(n)), v(std::string(x)) {}
};

/// Appends the JSON string literal for `s` (quotes, escapes, control characters).
inline void append_json_string(std::string &out, std::string_view s) {
  out += '"';
  for (unsigned char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 0x20) out += std::format("\\u{:04x}", c);
      else out += static_cast<char>(c);
    }
  }
  out += '"';
}

inline void append_json_value(std::string &out, value const &v) {
  if (auto const *s = std::get_if<std::string>(&v)) append_json_string(out, *s);
  else if (auto const *b = std::get_if<bool>(&v)) out += *b ? "true" : "false";
  else if (auto const *i = std::get_if<std::int64_t>(&v)) out += std::format("{}", *i);
  else if (double d = std::get<double>(v); std::isfinite(d)) out += std::format("{}", d);
  else out += "null"; // JSON has no NaN or infinity
}

/// Thread-safe appender. One mutex-guarded write and flush per record, so an
/// interrupted run leaves a valid prefix; a file is opened in append mode.
class writer {
public:
  writer(std::ostream &os, std::string_view tool, std::string_view tool_version, bool echo = false)
      : m_os(&os), m_echo(echo) { write_header(tool, tool_version); }

  writer(std::string const &path, std::string_view tool, std::string_view tool_version, bool echo = false)
      : m_file(std::make_unique<std::ofstream>(path, std::ios::app)), m_os(m_file.get()), m_echo(echo) {
    if (!*m_file) throw std::runtime_error("numsim-log: cannot open " + path);
    write_header(tool, tool_version);
  }

  /// Writes one record with the extra `fields`.
  void event(level lv, std::string_view kind, std::initializer_list<field> fields = {}) {
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
    std::string line = std::format("{{\"t\":{:.6f},\"level\":\"{}\",\"event\":", t, to_string(lv));
    append_json_string(line, kind);
    std::string human = std::format("[{:9.3f}s] {} {}", t, to_string(lv), kind);
    for (auto const &f : fields) {
      line += ',';
      append_json_string(line, f.name);
      line += ':';
      append_json_value(line, f.v);
      human += ' ' + f.name + '=';
      if (auto const *s = std::get_if<std::string>(&f.v)) human += *s;
      else append_json_value(human, f.v);
    }
    emit(line + "}\n", human);
  }

  void message(level lv, std::string text) { event(lv, "message", {{"text", std::move(text)}}); }
  void stage(std::string name, bool begin, int index = -1, int count = -1) {
    std::string line = std::format("{{\"t\":{:.6f},\"level\":\"info\",\"event\":\"stage\",\"name\":", elapsed());
    append_json_string(line, name);
    line += std::format(",\"phase\":\"{}\"", begin ? "begin" : "end");
    if (index >= 0) line += std::format(",\"index\":{}", index);
    if (count >= 0) line += std::format(",\"count\":{}", count);
    emit(line + "}\n", std::format("stage {} {}", name, begin ? "begin" : "end"));
  }
  void progress(double fraction) { event(level::info, "progress", {{"fraction", fraction}}); }
  void newton(int step, int substep, int iteration, double residual) {
    event(level::info, "newton", {{"step", step}, {"substep", substep}, {"iteration", iteration}, {"residual", residual}});
  }
  void diagnostic(level severity, std::string code, std::string message) {
    event(severity, "diagnostic", {{"severity", std::string(to_string(severity))}, {"code", std::move(code)}, {"message", std::move(message)}});
  }
  void stop(std::string reason) { event(level::info, "stop", {{"reason", std::move(reason)}}); }
  /// `values` becomes the nested "values" object of a result record.
  void result(std::initializer_list<field> values) {
    std::string line = std::format("{{\"t\":{:.6f},\"level\":\"info\",\"event\":\"result\",\"values\":{{", elapsed());
    bool first = true;
    for (auto const &f : values) {
      if (!first) line += ',';
      first = false;
      append_json_string(line, f.name);
      line += ':';
      append_json_value(line, f.v);
    }
    emit(line + "}}\n", "result");
  }

private:
  double elapsed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count(); }

  void write_header(std::string_view tool, std::string_view tool_version) {
    std::string line = "{\"format\":\"numsim-log\",\"version\":\"" + std::string(format_version) + "\",\"tool\":";
    append_json_string(line, tool);
    line += ",\"tool_version\":";
    append_json_string(line, tool_version);
    auto now = std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::system_clock::now());
    line += std::format(",\"started\":\"{:%FT%TZ}\"}}\n", now);
    emit(line, "");
  }

  void emit(std::string const &line, std::string const &human) {
    std::lock_guard lock(m_mutex);
    m_os->write(line.data(), static_cast<std::streamsize>(line.size()));
    m_os->flush();
    if (m_echo && !human.empty()) std::fprintf(stderr, "%s\n", human.c_str());
  }

  std::unique_ptr<std::ofstream> m_file;
  std::ostream *m_os;
  bool m_echo;
  std::mutex m_mutex;
  std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
};

} // namespace numsim::log

#endif // NUMSIM_CORE_LOG_LOG_WRITER_H
