#ifndef NUMSIM_CORE_LOG_LOG_WRITER_H
#define NUMSIM_CORE_LOG_LOG_WRITER_H

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <initializer_list>
#include <concepts>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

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

using value = std::variant<bool, std::int64_t, std::uint64_t, double, std::string>;

template <class T>
concept field_value = std::same_as<std::remove_cvref_t<T>, bool> || std::integral<std::remove_cvref_t<T>> ||
                      std::floating_point<std::remove_cvref_t<T>> || std::convertible_to<T, std::string_view>;

/// A named value of an event; accepts bool, any integer, floating point and string types.
/// Unsigned values above INT64_MAX are kept unsigned.
struct field {
  std::string name;
  value v;
  template <field_value T> field(std::string n, T &&x) : name(std::move(n)), v(make(std::forward<T>(x))) {}

private:
  template <class T> static value make(T &&x) {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::same_as<U, bool>) return value(std::in_place_type<bool>, x);
    else if constexpr (std::integral<U>) {
      if constexpr (std::is_unsigned_v<U>) {
        if (static_cast<std::uint64_t>(x) > static_cast<std::uint64_t>(INT64_MAX))
          return value(std::in_place_type<std::uint64_t>, static_cast<std::uint64_t>(x));
      }
      return value(std::in_place_type<std::int64_t>, static_cast<std::int64_t>(x));
    } else if constexpr (std::floating_point<U>) return value(std::in_place_type<double>, static_cast<double>(x));
    else return value(std::in_place_type<std::string>, std::string_view(x));
  }
};

/// Appends the JSON string literal for `s`. Control characters are escaped; each
/// invalid UTF-8 sequence becomes U+FFFD, so the line is always valid JSON.
inline void append_json_string(std::string &out, std::string_view s) {
  out += '"';
  for (std::size_t i = 0; i < s.size();) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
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
      ++i;
      continue;
    }
    unsigned char lo = 0x80, hi = 0xBF;
    std::size_t need = 0;
    if (c >= 0xC2 && c <= 0xDF) need = 1;
    else if (c == 0xE0) { need = 2; lo = 0xA0; }
    else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) need = 2;
    else if (c == 0xED) { need = 2; hi = 0x9F; }
    else if (c == 0xF0) { need = 3; lo = 0x90; }
    else if (c >= 0xF1 && c <= 0xF3) need = 3;
    else if (c == 0xF4) { need = 3; hi = 0x8F; }
    std::size_t j = i + 1, got = 0;
    while (need && got < need && j < s.size() && static_cast<unsigned char>(s[j]) >= lo &&
           static_cast<unsigned char>(s[j]) <= hi) {
      ++j; ++got; lo = 0x80; hi = 0xBF;
    }
    if (need && got == need) out.append(s.substr(i, j - i));
    else out += "\xEF\xBF\xBD";
    i = j;
  }
  out += '"';
}

inline void append_json_value(std::string &out, value const &v) {
  if (auto const *s = std::get_if<std::string>(&v)) append_json_string(out, *s);
  else if (auto const *b = std::get_if<bool>(&v)) out += *b ? "true" : "false";
  else if (auto const *i = std::get_if<std::int64_t>(&v)) out += std::format("{}", *i);
  else if (auto const *u = std::get_if<std::uint64_t>(&v)) out += std::format("{}", *u);
  else if (double d = std::get<double>(v); std::isfinite(d)) out += std::format("{}", d);
  else out += "null"; // JSON has no NaN or infinity
}

/// Thread-safe writer of one run. One mutex-guarded write and flush per record, so an
/// interrupted run leaves a valid prefix. Opening a file truncates it: one run per file.
class writer {
public:
  writer(std::ostream &os, std::string_view tool, std::string_view tool_version, bool echo = false)
      : m_os(&os), m_echo(echo) { write_header(tool, tool_version); }

  writer(std::string const &path, std::string_view tool, std::string_view tool_version, bool echo = false)
      : m_file(std::make_unique<std::ofstream>(path, std::ios::out | std::ios::trunc)), m_os(m_file.get()), m_echo(echo) {
    if (!*m_file) throw std::runtime_error("numsim-log: cannot open " + path);
    write_header(tool, tool_version);
  }

  writer(writer const &) = delete;
  writer &operator=(writer const &) = delete;

  /// Writes one record with the extra `fields`; the keys t, level and event are reserved
  /// and throw std::invalid_argument.
  void event(level lv, std::string_view kind, std::initializer_list<field> fields = {}) {
    for (auto const &f : fields)
      if (f.name == "t" || f.name == "level" || f.name == "event")
        throw std::invalid_argument("numsim-log: reserved field name '" + f.name + "'");
    record(lv, kind, fields.begin(), fields.end());
  }

  void message(level lv, std::string text) { event(lv, "message", {{"text", std::move(text)}}); }
  void stage(std::string name, bool begin, int index = -1, int count = -1) {
    std::vector<field> f{{"name", std::move(name)}, {"phase", begin ? "begin" : "end"}};
    if (index >= 0) f.emplace_back("index", index);
    if (count >= 0) f.emplace_back("count", count);
    record(level::info, "stage", f.data(), f.data() + f.size());
  }
  /// `fraction` must be finite; `text` is an optional status line.
  void progress(double fraction, std::optional<std::string_view> text = {}) {
    if (!std::isfinite(fraction)) throw std::invalid_argument("numsim-log: progress fraction must be finite");
    std::vector<field> f{{"fraction", fraction}};
    if (text) f.emplace_back("text", *text);
    record(level::info, "progress", f.data(), f.data() + f.size());
  }
  void newton(int step, int substep, int iteration, double residual, std::optional<int> cg_iterations = {},
              std::optional<double> seconds = {}) {
    std::vector<field> f{{"step", step}, {"substep", substep}, {"iteration", iteration}, {"residual", residual}};
    if (cg_iterations) f.emplace_back("cg_iterations", *cg_iterations);
    if (seconds && std::isfinite(*seconds)) f.emplace_back("seconds", *seconds);
    record(level::info, "newton", f.data(), f.data() + f.size());
  }
  void diagnostic(level severity, std::string code, std::string message, std::optional<std::string_view> path = {}) {
    std::vector<field> f{{"severity", to_string(severity)}, {"code", std::move(code)}, {"message", std::move(message)}};
    if (path) f.emplace_back("path", *path);
    record(severity, "diagnostic", f.data(), f.data() + f.size());
  }
  void stop(std::string reason, std::optional<double> reached = {}, std::optional<double> target = {}) {
    std::vector<field> f{{"reason", std::move(reason)}};
    if (reached) f.emplace_back("reached", *reached);
    if (target) f.emplace_back("target", *target);
    record(level::info, "stop", f.data(), f.data() + f.size());
  }
  /// `values` becomes the nested "values" object of a result record.
  void result(std::initializer_list<field> values) {
    record(level::info, "result", values.begin(), values.end(), "values");
  }

private:
  double elapsed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count(); }

  /// The one record builder. With `nest` the fields go into an object of that name.
  void record(level lv, std::string_view kind, field const *first, field const *last, char const *nest = nullptr) {
    double t = elapsed();
    std::string line = std::format("{{\"t\":{:.6f},\"level\":\"{}\",\"event\":", t, to_string(lv));
    append_json_string(line, kind);
    if (nest) line += std::format(",\"{}\":{{", nest);
    std::string human;
    if (m_echo) human = std::format("[{:9.3f}s] {} {}", t, to_string(lv), kind);
    bool firstField = true;
    for (auto const *f = first; f != last; ++f) {
      if (!nest || !firstField) line += ',';
      firstField = false;
      append_json_string(line, f->name);
      line += ':';
      append_json_value(line, f->v);
      if (m_echo) {
        human += ' ' + f->name + '=';
        if (auto const *s = std::get_if<std::string>(&f->v)) human += *s;
        else append_json_value(human, f->v);
      }
    }
    if (nest) line += '}';
    emit(line + "}\n", human);
  }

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
