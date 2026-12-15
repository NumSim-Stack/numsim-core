// numsim-log writer, reader and conformance checks.

#include <numsim-core/log/log_reader.h>
#include <numsim-core/log/log_writer.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

namespace nl = numsim::log;
using json = nlohmann::json;

namespace {
auto read(std::string const &text) {
  std::istringstream in(text);
  return nl::read_log<json>(in);
}
std::string header_line(std::string const &version = "1.0") {
  return R"({"format":"numsim-log","version":")" + version + R"(","tool":"t","tool_version":"1","started":"2026-01-01T00:00:00Z"})" "\n";
}
} // namespace

TEST(LogWriter, RoundTripAllEvents) {
  std::ostringstream os;
  {
    nl::writer w(os, "mytool", "2.1");
    w.message(nl::level::info, "hello");
    w.stage("assemble", true, 0, 3);
    w.progress(0.5);
    w.newton(1, 2, 3, 1e-9);
    w.event(nl::level::info, "newton", {{"step", 1}, {"substep", 1}, {"iteration", 4}, {"residual", 2.5}, {"cg_iterations", 17}});
    w.diagnostic(nl::level::warning, "rve.volume_fraction_short", "short");
    w.stop("converged");
    w.result({{"energy", 1.5}, {"ok", true}, {"n", 7}, {"name", "x"}});
  }
  auto log = read(os.str());
  EXPECT_EQ(log.header["tool"], "mytool");
  EXPECT_EQ(log.header["tool_version"], "2.1");
  ASSERT_EQ(log.records.size(), 8u);
  EXPECT_EQ(log.records[0]["text"], "hello");
  EXPECT_EQ(log.records[1]["count"], 3);
  EXPECT_EQ(log.records[3]["residual"], 1e-9);
  EXPECT_EQ(log.records[4]["cg_iterations"], 17);
  EXPECT_EQ(log.records[5]["code"], "rve.volume_fraction_short");
  EXPECT_EQ(log.records[7]["values"]["ok"], true);
  EXPECT_EQ(log.records[7]["values"]["n"], 7);
}

TEST(LogWriter, EscapesStrings) {
  std::ostringstream os;
  std::string nasty = "q\"b\\n\n\t\x01 \xc3\xa4";
  nl::writer w(os, "t", "1");
  w.message(nl::level::info, nasty);
  EXPECT_EQ(read(os.str()).records[0]["text"], nasty);
}

TEST(LogWriter, NonFiniteBecomesNull) {
  std::ostringstream os;
  nl::writer w(os, "t", "1");
  w.newton(0, 0, 0, std::nan(""));
  EXPECT_TRUE(read(os.str()).records[0]["residual"].is_null());
}

TEST(LogWriter, FlushesEachRecord) {
  auto path = std::filesystem::temp_directory_path() / "numsim_log_flush_test.jsonl";
  std::filesystem::remove(path);
  nl::writer w(path.string(), "t", "1");
  w.message(nl::level::info, "one");
  std::ifstream in(path); // read while the writer is still open
  std::string line;
  int n = 0;
  while (std::getline(in, line)) ++n;
  EXPECT_EQ(n, 2);
  w.message(nl::level::info, "two");
  std::ifstream in2(path);
  n = 0;
  while (std::getline(in2, line)) ++n;
  EXPECT_EQ(n, 3);
  std::filesystem::remove(path);
}

TEST(LogWriter, ConcurrentAppendsKeepLinesIntact) {
  std::ostringstream os;
  nl::writer w(os, "t", "1");
  std::vector<std::thread> ts;
  for (int k = 0; k < 4; ++k)
    ts.emplace_back([&w, k] { for (int i = 0; i < 100; ++i) w.newton(k, 0, i, 1.0); });
  for (auto &t : ts) t.join();
  EXPECT_EQ(read(os.str()).records.size(), 400u);
}

TEST(LogWriter, UnwritablePathThrows) {
  EXPECT_THROW(nl::writer("/nonexistent_dir/x.jsonl", "t", "1"), std::runtime_error);
}

TEST(LogReader, HeaderChecks) {
  EXPECT_THROW(read(""), nl::log_error);
  EXPECT_THROW(read(R"({"format":"other"})" "\n"), nl::log_error);
  EXPECT_THROW(read(R"({"format":"numsim-log","version":"1.0"})" "\n"), nl::log_error);
  try {
    read(header_line("2.0"));
    FAIL();
  } catch (nl::log_error const &e) {
    EXPECT_NE(std::string(e.what()).find("unsupported numsim-log version 2.0"), std::string::npos);
  }
  EXPECT_NO_THROW(read(header_line("1.7")));
}

TEST(LogReader, ToleratesUnknownEventsAndFields) {
  auto log = read(header_line("1.3") +
                  R"({"t":0.1,"level":"info","event":"future_kind","anything":[1,2]})" "\n"
                  R"({"t":0.2,"level":"info","event":"message","text":"a","extra":1})" "\n");
  EXPECT_EQ(log.records.size(), 2u);
}

TEST(LogReader, RejectsBadRecords) {
  auto bad = [](std::string const &rec) { return [rec] { read(header_line() + rec + "\n"); }; };
  EXPECT_THROW(bad(R"({"t":0,"level":"loud","event":"message","text":"a"})")(), nl::log_error);
  EXPECT_THROW(bad(R"({"t":0,"level":"info","event":"message"})")(), nl::log_error);
  EXPECT_THROW(bad(R"({"t":0,"level":"info","event":"progress","fraction":2})")(), nl::log_error);
  EXPECT_THROW(bad(R"({"t":0,"level":"info","event":"stage","name":"a","phase":"middle"})")(), nl::log_error);
  EXPECT_THROW(bad("not json")(), nl::log_error);
}

TEST(LogReader, InterruptedRunLeavesValidPrefix) {
  auto log = read(header_line() + R"({"t":0,"level":"info","event":"message","text":"a"})" "\n");
  EXPECT_EQ(log.records.size(), 1u);
}
