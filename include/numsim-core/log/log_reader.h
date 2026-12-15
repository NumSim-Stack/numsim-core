#ifndef NUMSIM_CORE_LOG_LOG_READER_H
#define NUMSIM_CORE_LOG_LOG_READER_H

#include <numsim-core/log/log_writer.h>

#include <istream>
#include <stdexcept>
#include <string>
#include <vector>

/// Reader and conformance check for numsim-log, generic over the JSON type
/// (nlohmann::json fits). Unknown events and fields are accepted (minor-version rule).
namespace numsim::log {

struct log_error : std::runtime_error { using std::runtime_error::runtime_error; };

template <class Json> struct log_contents { Json header; std::vector<Json> records; };

namespace detail {
template <class Json> void require(Json const &r, char const *key, bool (Json::*is)() const noexcept) {
  if (!r.contains(key) || !(r.at(key).*is)()) throw log_error(std::string("field '") + key + "' missing or of the wrong type");
}
} // namespace detail

/// Throws log_error unless `h` is a numsim-log header of a known major version.
template <class Json> void check_header(Json const &h) {
  using detail::require;
  if (!h.is_object() || !h.contains("format") || h.at("format") != "numsim-log") throw log_error("not a numsim-log header");
  require(h, "version", &Json::is_string);
  require(h, "tool", &Json::is_string);
  require(h, "tool_version", &Json::is_string);
  require(h, "started", &Json::is_string);
  std::string v = h.at("version").template get<std::string>();
  if (v.substr(0, v.find('.')) != format_version.substr(0, format_version.find('.')))
    throw log_error("unsupported numsim-log version " + v + " (this reader knows major " + std::string(format_version.substr(0, 1)) + ")");
}

/// Throws log_error unless `r` is a valid record; events of unknown kind pass.
template <class Json> void check_record(Json const &r) {
  using detail::require;
  if (!r.is_object()) throw log_error("record is not an object");
  require(r, "t", &Json::is_number);
  require(r, "level", &Json::is_string);
  require(r, "event", &Json::is_string);
  std::string lv = r.at("level").template get<std::string>();
  if (lv != "debug" && lv != "info" && lv != "warning" && lv != "error") throw log_error("unknown level " + lv);
  std::string e = r.at("event").template get<std::string>();
  if (e == "message") require(r, "text", &Json::is_string);
  else if (e == "stage") {
    require(r, "name", &Json::is_string);
    require(r, "phase", &Json::is_string);
    if (r.at("phase") != "begin" && r.at("phase") != "end") throw log_error("phase must be begin or end");
  } else if (e == "progress") {
    require(r, "fraction", &Json::is_number);
    if (r.at("fraction") < 0 || r.at("fraction") > 1) throw log_error("fraction outside 0..1");
  } else if (e == "newton") {
    for (char const *k : {"step", "substep", "iteration"}) require(r, k, &Json::is_number_integer);
    if (!r.contains("residual") || !(r.at("residual").is_number() || r.at("residual").is_null()))
      throw log_error("field 'residual' must be a number or null");
  } else if (e == "diagnostic") {
    for (char const *k : {"severity", "code", "message"}) require(r, k, &Json::is_string);
  } else if (e == "stop") require(r, "reason", &Json::is_string);
  else if (e == "result") require(r, "values", &Json::is_object);
}

/// Reads and checks a whole log; a bad line throws log_error naming its number.
template <class Json> log_contents<Json> read_log(std::istream &in) {
  log_contents<Json> out;
  std::string line;
  bool first = true;
  for (std::size_t n = 1; std::getline(in, line); ++n) {
    if (line.empty()) continue;
    try {
      Json j = Json::parse(line);
      if (first) { check_header(j); out.header = std::move(j); first = false; }
      else { check_record(j); out.records.push_back(std::move(j)); }
    } catch (log_error const &e) { throw log_error("line " + std::to_string(n) + ": " + e.what()); }
    catch (std::exception const &e) { throw log_error("line " + std::to_string(n) + ": " + e.what()); }
  }
  if (first) throw log_error("empty log: no header");
  return out;
}

} // namespace numsim::log

#endif // NUMSIM_CORE_LOG_LOG_READER_H
