#include <numsim-core/log/logger.h>

#include <gtest/gtest.h>

#include <atomic>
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
struct counted {
  static constexpr std::string_view kind = "demo.counted";
  int *calls;
  json fields() const {
    ++*calls;
    return json::object();
  }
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
  EXPECT_EQ(l[0]["vocabularies"], (json{{"core", "1.1"}, {"demo", "1.0"}}));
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

TEST(Log, StageEvent) {
  std::vector<record> got;
  logger lg;
  lg.add_sink([&](record const &r) { got.push_back(r); });
  lg.emit(core::stage{"assemble", "begin", {{"dofs", 12}}});
  lg.emit(core::stage{"assemble", "end"});
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(got[0].kind, "stage");
  EXPECT_EQ(got[0].fields, (json{{"name", "assemble"}, {"phase", "begin"}, {"dofs", 12}}));
  EXPECT_EQ(got[1].fields, (json{{"name", "assemble"}, {"phase", "end"}}));
}

TEST(Log, ThrottleHoldsLatestAndFlushesBeforeOtherKinds) {
  using namespace std::chrono;
  steady_clock::time_point clk{};
  std::vector<std::string> got;
  logger lg;
  lg.add_sink(throttle([&](record const &r) { got.push_back(r.kind + (r.fields.contains("fraction") ? r.fields["fraction"].dump() : "")); },
                       100ms, {"progress"}, [&] { return clk; }));
  lg.emit(core::progress{0.1, ""});
  lg.emit(core::progress{0.2, ""}); // held
  lg.emit(core::progress{0.3, ""}); // replaces 0.2
  lg.emit(core::stage{"a", "begin"}); // 0.3 first, then the stage
  clk += 99ms;
  lg.emit(core::progress{0.4, ""}); // held again
  clk += 1ms;
  lg.emit(core::progress{0.5, ""}); // interval over: passes, drops 0.4
  EXPECT_EQ(got, (std::vector<std::string>{"progress0.1", "progress0.3", "stage", "progress0.5"}));
}

TEST(Log, ThrottleAlwaysPassesCompletion) {
  std::chrono::steady_clock::time_point clk{};
  std::vector<double> got;
  logger lg;
  lg.add_sink(throttle([&](record const &r) { got.push_back(r.fields["fraction"]); }, std::chrono::seconds(1),
                       {"progress"}, [&] { return clk; }));
  lg.emit(core::progress{0.1, ""});
  lg.emit(core::progress{0.9, ""});
  lg.emit(core::progress{1.0, ""});
  EXPECT_EQ(got, (std::vector<double>{0.1, 1.0}));
}

TEST(Log, ThrottleTimesEachKindAndPassesOthers) {
  std::chrono::steady_clock::time_point clk{};
  int n = 0;
  logger lg;
  lg.add_sink(throttle([&](record const &) { ++n; }, std::chrono::seconds(1), {"demo.iteration", "progress"},
                       [&] { return clk; }));
  lg.emit(demo_iteration{1, 1.0});
  lg.emit(core::progress{0.5, ""}); // own timer: passes
  lg.emit(demo_iteration{2, 0.5}); // held
  lg.emit(core::message{"x"}); // flushes the held one, then passes
  EXPECT_EQ(n, 4);
}

TEST(Log, StagePhasesAndReservedExtra) {
  EXPECT_NO_THROW(core::stage("a", "fail").fields());
  EXPECT_THROW(core::stage("a", "oops").fields(), std::invalid_argument);
  EXPECT_THROW(core::stage("a", "begin", {{"phase", 1}}).fields(), std::invalid_argument);
  EXPECT_THROW(core::stage("a", "begin", {{"t", 1}}).fields(), std::invalid_argument);
}

TEST(Log, ScopedStageEndsAndFails) {
  std::vector<std::string> got;
  logger lg;
  lg.add_sink([&](record const &r) { got.push_back(r.fields["name"].get<std::string>() + ":" + r.fields["phase"].get<std::string>()); });
  { core::scoped_stage s(lg, "ok"); }
  try {
    core::scoped_stage s(lg, "bad");
    throw std::runtime_error("x");
  } catch (std::exception const &) {
  }
  EXPECT_EQ(got, (std::vector<std::string>{"ok:begin", "ok:end", "bad:begin", "bad:fail"}));
}

TEST(Log, EmitWithoutSinkSkipsFields) {
  int calls = 0;
  logger lg;
  lg.emit(counted{&calls});
  EXPECT_EQ(calls, 0);
  lg.add_sink([](record const &) {});
  lg.emit(counted{&calls});
  EXPECT_EQ(calls, 1);
}

TEST(Log, JsonlWriteFailureIsReportedOnceAndNeverThrows) {
  if (!std::filesystem::exists("/dev/full")) GTEST_SKIP();
  testing::internal::CaptureStderr();
  logger lg;
  lg.add_sink(logger::jsonl_file("/dev/full", make_header("demo", "0.1")));
  EXPECT_NO_THROW(lg.emit(core::message{"a"}));
  EXPECT_NO_THROW(lg.emit(core::message{"b"}));
  auto err = testing::internal::GetCapturedStderr();
  EXPECT_NE(err.find("writing /dev/full failed"), std::string::npos);
  EXPECT_EQ(err.find("failed"), err.rfind("failed"));
}

TEST(Log, HeaderAssignsCoreVersion) {
  EXPECT_EQ(make_header("t", "1", {{"core", "0.9"}})["vocabularies"]["core"], "1.1");
}

TEST(Log, SinksNeverOverlap) {
  std::atomic<bool> inside{false};
  std::atomic<int> overlaps{0};
  std::atomic<int> n{0};
  logger lg;
  lg.add_sink([&](record const &) {
    if (inside.exchange(true)) ++overlaps;
    std::this_thread::yield();
    ++n;
    inside = false;
  });
  std::vector<std::thread> ts;
  for (int i = 0; i < 4; ++i)
    ts.emplace_back([&] { for (int k = 0; k < 500; ++k) lg.emit(core::message{"x"}); });
  for (auto &t : ts) t.join();
  EXPECT_EQ(overlaps, 0);
  EXPECT_EQ(n, 2000);
}

TEST(Log, AddSinksWhileEmitting) {
  std::atomic<bool> stop{false};
  logger lg;
  lg.add_sink([](record const &) {});
  std::thread emitter([&] { while (!stop) lg.emit(core::message{"x"}); });
  std::atomic<int> seen{0};
  for (int i = 0; i < 50; ++i) lg.add_sink([&](record const &) { ++seen; });
  stop = true;
  emitter.join();
  lg.emit(core::message{"last"});
  EXPECT_GE(seen, 50);
}
