#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/telemetry_sample.hpp"

#include <gtest/gtest.h>

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
#include <duckdb.h>
#endif

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

namespace {

using octulip::ext::flight::CrashDumper;
using octulip::ext::flight::FlightDumpHeader;
using octulip::ext::flight::SampleFlags;
using octulip::ext::flight::TelemetrySample;
using octulip::ext::flight::kFlightDumpMagic;
using octulip::ext::flight::kFlightDumpVersion;

int normalize_exit_code(int raw) noexcept {
#if defined(_WIN32)
  return raw;
#else
  if (WIFEXITED(raw)) {
    return WEXITSTATUS(raw);
  }
  return -1;
#endif
}

std::string read_text_file(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

std::size_t count_csv_data_rows(const std::filesystem::path &path) {
  std::ifstream in(path);
  std::string line;
  std::size_t count = 0;
  while (std::getline(in, line)) {
    if (!line.empty()) {
      ++count;
    }
  }
  return count > 0 ? count - 1 : 0; // exclude header
}

std::vector<std::byte> read_binary(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  const auto sz = static_cast<std::size_t>(in.tellg());
  std::vector<std::byte> buf(sz);
  in.seekg(0);
  in.read(reinterpret_cast<char *>(buf.data()),
          static_cast<std::streamsize>(sz));
  return buf;
}

void write_binary(const std::filesystem::path &path,
                  const std::vector<std::byte> &buf) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char *>(buf.data()),
            static_cast<std::streamsize>(buf.size()));
}

class TempDir {
public:
  explicit TempDir(const char *tag)
      : path_(std::filesystem::temp_directory_path() / tag) {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    std::filesystem::create_directories(path_, ec);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  [[nodiscard]] const std::filesystem::path &path() const noexcept {
    return path_;
  }

private:
  std::filesystem::path path_;
};

int run_reader(const std::string &args, const std::filesystem::path &log_path) {
  const std::string inner = std::string("\"") + OCTULIP_FLIGHT_READER_BIN +
                            "\" " + args + " > \"" + log_path.string() +
                            "\" 2>&1";
#if defined(_WIN32)
  const std::string cmd = "\"" + inner + "\"";
#else
  const std::string &cmd = inner;
#endif
  return normalize_exit_code(std::system(cmd.c_str()));
}

void write_valid_dump(const std::filesystem::path &dump_path,
                      std::size_t count) {
  std::vector<TelemetrySample> samples(count);
  for (std::size_t i = 0; i < count; ++i) {
    samples[i].rdtscp = 1000000ULL + static_cast<uint64_t>(i) * 5000ULL;
    samples[i].sequence_id = static_cast<uint64_t>(i + 1);
    samples[i].epoch_id = static_cast<uint32_t>(i / 2 + 1);
    samples[i].mission_id = 42u;
    samples[i].channel_id = static_cast<uint16_t>(i % 4);
    samples[i].flags =
        (i + 1 == count)
            ? static_cast<uint16_t>(SampleFlags::CrashMarker)
            : static_cast<uint16_t>(SampleFlags::EpochStart);
    samples[i].payload[0] = static_cast<uint8_t>(0x30 + i);
  }

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(dump_path.string().c_str()));
  const auto span = std::as_bytes(std::span<const TelemetrySample>{samples});
  const std::size_t written = dumper.dump_span(span);
  dumper.close();
  ASSERT_EQ(written, sizeof(FlightDumpHeader) + span.size());
}

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
int64_t query_scalar_i64(const char *db_path, const char *sql) {
  duckdb_database db = nullptr;
  duckdb_connection con = nullptr;
  EXPECT_EQ(duckdb_open(db_path, &db), DuckDBSuccess);
  EXPECT_EQ(duckdb_connect(db, &con), DuckDBSuccess);
  duckdb_result res{};
  EXPECT_EQ(duckdb_query(con, sql, &res), DuckDBSuccess);
  const int64_t val = duckdb_value_int64(&res, 0, 0);
  duckdb_destroy_result(&res);
  duckdb_disconnect(&con);
  duckdb_close(&db);
  return val;
}
#endif

} // namespace

TEST(FlightDumpReaderIntegrity, ValidDumpExportsCsvDuckDbAndParquet) {
  TempDir tmp("octulip_fdr_valid");
  const auto dump_path = tmp.path() / "flight_dump.bin";
  const auto csv_path = tmp.path() / "telemetry.csv";
  const auto db_path = tmp.path() / "session.duckdb";
  const auto parquet_path = tmp.path() / "dataset.parquet";
  const auto log_path = tmp.path() / "stdout.log";

  constexpr std::size_t kSampleCount = 12;
  write_valid_dump(dump_path, kSampleCount);

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
  const std::string args = "\"" + dump_path.string() + "\" --run-id test_run "
                           "--out-csv \"" + csv_path.string() +
                           "\" --out-duckdb \"" + db_path.string() +
                           "\" --out-parquet \"" + parquet_path.string() + "\"";
#else
  const std::string args = "\"" + dump_path.string() + "\" --run-id test_run "
                           "--out-csv \"" + csv_path.string() + "\"";
#endif
  EXPECT_EQ(run_reader(args, log_path), 0);

  const std::string log = read_text_file(log_path);
  EXPECT_NE(log.find("Header          : OK"), std::string::npos);
  EXPECT_NE(log.find("Valid / Bad     : 12 / 0"), std::string::npos);
  EXPECT_NE(log.find("FNV-1a64        : OK"), std::string::npos);
  EXPECT_NE(log.find("CrashMarker"), std::string::npos);
  EXPECT_EQ(count_csv_data_rows(csv_path), kSampleCount);

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
  ASSERT_TRUE(std::filesystem::exists(db_path));
  ASSERT_TRUE(std::filesystem::exists(parquet_path));
  EXPECT_EQ(
      query_scalar_i64(db_path.string().c_str(),
                       "SELECT COUNT(*) FROM telemetry_frames;"),
      static_cast<int64_t>(kSampleCount));
  const std::string pq_sql =
      "SELECT COUNT(*) FROM read_parquet('" +
      parquet_path.generic_string() + "');";
  EXPECT_EQ(query_scalar_i64(":memory:", pq_sql.c_str()),
            static_cast<int64_t>(kSampleCount));
#endif
}

TEST(FlightDumpReaderIntegrity, DetectsTruncatedTail) {
  TempDir tmp("octulip_fdr_trunc");
  const auto valid_path = tmp.path() / "valid.bin";
  const auto trunc_path = tmp.path() / "truncated.bin";
  const auto log_path = tmp.path() / "stdout.log";

  write_valid_dump(valid_path, 8);
  auto bytes = read_binary(valid_path);
  ASSERT_GT(bytes.size(), sizeof(FlightDumpHeader) + 5);
  bytes.resize(bytes.size() - 3); // strip 3 trailing bytes
  write_binary(trunc_path, bytes);

  EXPECT_EQ(run_reader("\"" + trunc_path.string() + "\"", log_path), 4);
  const std::string log = read_text_file(log_path);
  EXPECT_NE(log.find("TRUNCATED/SIZE_MISMATCH"), std::string::npos);
  EXPECT_NE(log.find("trailing_partial_bytes=61"), std::string::npos);
}

TEST(FlightDumpReaderIntegrity, DetectsPayloadBitFlipChecksumMismatch) {
  TempDir tmp("octulip_fdr_corrupt");
  const auto valid_path = tmp.path() / "valid.bin";
  const auto bad_path = tmp.path() / "corrupt.bin";
  const auto log_path = tmp.path() / "stdout.log";

  write_valid_dump(valid_path, 8);
  auto bytes = read_binary(valid_path);
  bytes[sizeof(FlightDumpHeader) + 17] ^= std::byte{0x01};
  write_binary(bad_path, bytes);

  EXPECT_EQ(run_reader("\"" + bad_path.string() + "\"", log_path), 3);
  const std::string log = read_text_file(log_path);
  EXPECT_NE(log.find("FNV-1a64        : MISMATCH"), std::string::npos);
}

TEST(FlightDumpReaderIntegrity, RejectsInvalidHeaderMagicAndVersion) {
  TempDir tmp("octulip_fdr_badhdr");
  const auto bad_magic_path = tmp.path() / "bad_magic.bin";
  const auto bad_ver_path = tmp.path() / "bad_ver.bin";
  const auto log_path = tmp.path() / "stdout.log";

  FlightDumpHeader hdr{};
  hdr.magic = 0xDEADBEEFDEADBEEFULL;
  std::vector<std::byte> buf(sizeof(hdr));
  std::memcpy(buf.data(), &hdr, sizeof(hdr));
  write_binary(bad_magic_path, buf);
  EXPECT_EQ(run_reader("\"" + bad_magic_path.string() + "\"", log_path), 2);
  EXPECT_NE(read_text_file(log_path).find("Invalid magic"), std::string::npos);

  hdr.magic = kFlightDumpMagic;
  hdr.version = kFlightDumpVersion + 99;
  std::memcpy(buf.data(), &hdr, sizeof(hdr));
  write_binary(bad_ver_path, buf);
  EXPECT_EQ(run_reader("\"" + bad_ver_path.string() + "\"", log_path), 2);
  EXPECT_NE(read_text_file(log_path).find("Unsupported version"),
            std::string::npos);
}
