#include <numsim-core/log/logger.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

using namespace numsim::log;

namespace {
struct demo_iteration {
  static constexpr std::string_view kind = "demo.iteration";
  int iteration;
  double residual;
  json fields() const { return {{"iteration", iteration}, {"residual", residual}}; }
};
static_assert(log_event<demo_iteration> && log_event<core::message>);

std::string tmp(char const *name) { return (std::filesystem::temp_directory_path() / name).string(); }

std::vector<json> read_lines(std::string const &path) {
  std::ifstream in(path);
  std::vector<json> out;
  for (std::string l; std::getline(in, l);) out.push_back(json::parse(l));
  return out;
}

// Envelope check by hand (no schema validator in the test build).
void check_envelope(std::vector<json> const &lines) {
  ASSERT_FALSE(lines.empty());
  for (auto k : {"format", "version", "tool", "tool_version", "started", "vocabularies"})
    EXPECT_TRUE(lines[0].contains(k)) << k;
  for (size_t i = 1; i < lines.size(); ++i) {
    EXPECT_TRUE(lines[i]["t"].is_number() && lines[i]["t"] >= 0);
    EXPECT_TRUE(lines[i]["level"].is_string());
    EXPECT_TRUE(lines[i]["event"].is_string());
  }
}
} // namespace

TEST(Log, RoundTripTypedEventAndCore) {
  auto path = tmp("numsim_log_rt.jsonl");
  logger lg;
  lg.add_sink(logger::jsonl_file(path, make_header("demo", "0.1", {{"demo", "1.0"}})));
  lg.emit(demo_iteration{3, 1e-8});
  lg.emit(core::diagnostic{level::warning, "rve.volume_fraction_short", "short", "a/b"});
  lg.emit(core::stop{"converged", 1e-9, std::nullopt});
  lg.emit(level::info, "demo.free", {{"x", 1}});
  auto l = read_lines(path);
  ASSERT_EQ(l.size(), 5u);
  check_envelope(l);
  EXPECT_EQ(l[0]["vocabularies"], (json{{"core", "1.0"}, {"demo", "1.0"}}));
  EXPECT_EQ(l[1]["event"], "demo.iteration");
  EXPECT_EQ(l[1]["iteration"], 3);
  EXPECT_EQ(l[2]["level"], "warning");
  EXPECT_EQ(l[2]["severity"], "warning");
  EXPECT_EQ(l[2]["path"], "a/b");
  EXPECT_FALSE(l[3].contains("target"));
  EXPECT_EQ(l[4]["x"], 1);
}

TEST(Log, ReopenTruncates) {
  auto path = tmp("numsim_log_trunc.jsonl");
  for (int run = 0; run < 2; ++run) {
    logger lg;
    lg.add_sink(logger::jsonl_file(path, make_header("demo", "0.1")));
    lg.emit(core::message{"run"});
  }
  EXPECT_EQ(read_lines(path).size(), 2u);
}

TEST(Log, InvalidUtf8BecomesReplacementChar) {
  auto path = tmp("numsim_log_utf8.jsonl");
  logger lg;
  lg.add_sink(logger::jsonl_file(path, make_header("demo", "0.1")));
  lg.emit(core::message{"bad \xff byte"});
  EXPECT_EQ(read_lines(path)[1]["text"], "bad \xEF\xBF\xBD byte");
}

TEST(Log, ReservedFieldNamesRejected) {
  logger lg;
  for (auto k : {"t", "level", "event"})
    EXPECT_THROW(lg.emit(level::info, "x", {{k, 1}}), std::invalid_argument);
  EXPECT_THROW(lg.emit(level::info, "x", json::array()), std::invalid_argument);
}

TEST(Log, ThreadsWriteWholeLines) {
  auto path = tmp("numsim_log_mt.jsonl");
  logger lg;
  lg.add_sink(logger::jsonl_file(path, make_header("demo", "0.1")));
  std::vector<std::thread> ts;
  for (int t = 0; t < 4; ++t)
    ts.emplace_back([&] { for (int i = 0; i < 200; ++i) lg.emit(demo_iteration{i, 0.5}); });
  for (auto &t : ts) t.join();
  auto l = read_lines(path); // parse throws on a torn line
  EXPECT_EQ(l.size(), 801u);
  check_envelope(l);
}

TEST(Log, TextSinkGenericAndCustom) {
  std::ostringstream os;
  logger lg;
  lg.add_sink(lg.text(os));
  lg.emit(demo_iteration{2, 0.5});
  EXPECT_EQ(os.str(), "info demo.iteration iteration=2 residual=0.5\n");
  lg.set_text("demo.iteration", [](record const &r) { return "it " + r.fields["iteration"].dump(); });
  lg.emit(demo_iteration{3, 0.25});
  EXPECT_NE(os.str().find("\nit 3\n"), std::string::npos);
}

TEST(Log, CollectingSink) {
  std::vector<record> got;
  logger lg;
  lg.add_sink([&](record const &r) { got.push_back(r); });
  lg.emit(core::progress{0.5, "half"});
  lg.emit(core::result{{{"E", 1.0}}}, level::debug);
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(got[0].kind, "progress");
  EXPECT_EQ(got[1].lvl, level::debug);
  EXPECT_EQ(got[1].fields["values"]["E"], 1.0);
}
