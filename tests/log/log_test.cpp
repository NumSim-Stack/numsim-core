// numsim-log writer, reader and conformance checks.

#include <numsim-core/log/log_reader.h>
#include <numsim-core/log/log_writer.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string_view>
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

// Unique temp file, removed on scope exit (after all streams are closed).
struct temp_file {
  std::filesystem::path path;
  temp_file() {
    auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           ("numsim_log_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()) + "_" +
            std::to_string(tick) + ".jsonl");
  }
  ~temp_file() { std::error_code ec; std::filesystem::remove(path, ec); }
};

int count_lines(std::filesystem::path const &p) {
  std::ifstream in(p);
  std::string line;
  int n = 0;
  while (std::getline(in, line)) ++n;
  return n;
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
  temp_file tmp;
  {
    nl::writer w(tmp.path.string(), "t", "1");
    w.message(nl::level::info, "one");
    EXPECT_EQ(count_lines(tmp.path), 2); // read while the writer is still open
    w.message(nl::level::info, "two");
    EXPECT_EQ(count_lines(tmp.path), 3);
  }
}

TEST(LogWriter, OpeningAFileStartsANewRun) {
  temp_file tmp;
  for (int k = 0; k < 2; ++k) {
    nl::writer w(tmp.path.string(), "t", "1");
    w.message(nl::level::info, "run");
  }
  std::ifstream in(tmp.path);
  auto log = nl::read_log<json>(in);
  EXPECT_EQ(log.records.size(), 1u);
  EXPECT_EQ(count_lines(tmp.path), 2);
}

TEST(LogWriter, InvalidUtf8BecomesReplacementCharacter) {
  std::ostringstream os;
  nl::writer w(os, "t", "1");
  w.message(nl::level::info, std::string("a\xff" "b"));
  w.message(nl::level::info, std::string("x\xe2\x82")); // truncated 3-byte sequence
  w.message(nl::level::info, std::string("\xc0\x80\xed\xa0\x80ok")); // overlong, surrogate
  auto log = read(os.str());
  ASSERT_EQ(log.records.size(), 3u);
  EXPECT_EQ(log.records[0]["text"], "a\xef\xbf\xbd" "b");
  EXPECT_EQ(log.records[1]["text"], "x\xef\xbf\xbd");
  EXPECT_EQ(log.records[2]["text"].get<std::string>().substr(log.records[2]["text"].get<std::string>().size() - 2), "ok");
}

TEST(LogWriter, FieldTypes) {
  std::ostringstream os;
  nl::writer w(os, "t", "1");
  unsigned u = 7;
  std::size_t big = std::numeric_limits<std::size_t>::max();
  w.event(nl::level::info, "types",
          {{"u", u}, {"sz", std::size_t{9}}, {"big", big}, {"sv", std::string_view("v")}, {"b", true},
           {"f", 1.5f}, {"d", 2.5}, {"neg", -3}, {"s", std::string("s")}, {"c", "lit"}});
  auto r = read(os.str()).records[0];
  EXPECT_EQ(r["u"], 7);
  EXPECT_EQ(r["sz"], 9);
  EXPECT_TRUE(r["big"].is_number_unsigned());
  EXPECT_EQ(r["big"].get<std::uint64_t>(), std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(r["sv"], "v");
  EXPECT_TRUE(r["b"].is_boolean());
  EXPECT_EQ(r["f"], 1.5);
  EXPECT_EQ(r["d"], 2.5);
  EXPECT_EQ(r["neg"], -3);
  EXPECT_EQ(r["s"], "s");
  EXPECT_EQ(r["c"], "lit");
}

TEST(LogWriter, OptionalParameters) {
  std::ostringstream os;
  nl::writer w(os, "t", "1");
  w.newton(1, 2, 3, 0.5, 11, 0.25);
  w.newton(1, 2, 4, 0.5);
  w.diagnostic(nl::level::warning, "a.b", "m", "x/y");
  w.diagnostic(nl::level::info, "a.b", "m");
  w.stop("done", 0.9, 1.0);
  w.stop("done");
  w.progress(0.5, "half");
  w.progress(0.6);
  auto rs = read(os.str()).records;
  EXPECT_EQ(rs[0]["cg_iterations"], 11);
  EXPECT_EQ(rs[0]["seconds"], 0.25);
  EXPECT_FALSE(rs[1].contains("cg_iterations"));
  EXPECT_FALSE(rs[1].contains("seconds"));
  EXPECT_EQ(rs[2]["path"], "x/y");
  EXPECT_FALSE(rs[3].contains("path"));
  EXPECT_EQ(rs[4]["reached"], 0.9);
  EXPECT_EQ(rs[4]["target"], 1.0);
  EXPECT_FALSE(rs[5].contains("reached"));
  EXPECT_EQ(rs[6]["text"], "half");
  EXPECT_FALSE(rs[7].contains("text"));
}

TEST(LogWriter, RejectsReservedKeysAndNonFiniteProgress) {
  std::ostringstream os;
  nl::writer w(os, "t", "1");
  EXPECT_THROW(w.event(nl::level::info, "x", {{"t", 1}}), std::invalid_argument);
  EXPECT_THROW(w.event(nl::level::info, "x", {{"level", "a"}}), std::invalid_argument);
  EXPECT_THROW(w.event(nl::level::info, "x", {{"event", "a"}}), std::invalid_argument);
  EXPECT_THROW(w.progress(std::nan("")), std::invalid_argument);
  EXPECT_THROW(w.progress(std::numeric_limits<double>::infinity()), std::invalid_argument);
  EXPECT_EQ(read(os.str()).records.size(), 0u);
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
  for (char const *bad : {"1", "1.0.1", "1.x", "1.", ".1", "", "v1.0"}) EXPECT_THROW(read(header_line(bad)), nl::log_error) << bad;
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
  EXPECT_THROW(bad(R"({"t":-1,"level":"info","event":"message","text":"a"})")(), nl::log_error);
  EXPECT_THROW(bad(R"({"t":0,"level":"info","event":"stage","name":"a","phase":"begin","index":-1})")(), nl::log_error);
  EXPECT_THROW(bad(R"({"t":0,"level":"info","event":"stage","name":"a","phase":"begin","count":-2})")(), nl::log_error);
  EXPECT_THROW(bad(R"({"t":0,"level":"info","event":"diagnostic","severity":"loud","code":"a.b","message":"m"})")(), nl::log_error);
  for (char const *code : {"A.b", "a..b", ".a", "a.", "a b", ""})
    EXPECT_THROW(bad(std::string(R"({"t":0,"level":"info","event":"diagnostic","severity":"info","code":")") + code + R"(","message":"m"})")(), nl::log_error) << code;
}

TEST(LogReader, InterruptedRunLeavesValidPrefix) {
  auto log = read(header_line() + R"({"t":0,"level":"info","event":"message","text":"a"})" "\n");
  EXPECT_EQ(log.records.size(), 1u);
}

TEST(LogReader, SkipsTruncatedLastLine) {
  auto log = read(header_line() + R"({"t":0,"level":"info","event":"message","text":"a"})" "\n"
                  R"({"t":1,"level":"info","event":"mess)");
  EXPECT_EQ(log.records.size(), 1u);
  // a complete record without its newline is also an unfinished write
  log = read(header_line() + R"({"t":0,"level":"info","event":"message","text":"a"})" "\n"
             R"({"t":1,"level":"info","event":"message","text":"b"})");
  EXPECT_EQ(log.records.size(), 1u);
}
