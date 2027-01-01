#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/flight_recorder.hpp"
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

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using octulip::ext::flight::CrashDumper;
using octulip::ext::flight::FlightChunkHeader;
using octulip::ext::flight::FlightDumpHeader;
using octulip::ext::flight::FlightPosePayload;
using octulip::ext::flight::FlightRecorder;
using octulip::ext::flight::SampleFlags;
using octulip::ext::flight::TelemetrySample;
using octulip::ext::flight::kFlightDumpMagic;
using octulip::ext::flight::kFlightDumpVersion;
using octulip::ext::flight::kPayloadSchemaFlightPose;

#if !defined(_WIN32)
int normalize_exit_code(int raw) noexcept {
  if (WIFEXITED(raw)) {
    return WEXITSTATUS(raw);
  }
  return -1;
}
#endif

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

#if defined(_WIN32)
std::string quote_win_arg(const std::string &arg) {
  if (arg.empty()) return "\"\"";
  if (arg.find_first_of(" \t\n\v\"") == std::string::npos) return arg;
  std::string out = "\"";
  std::size_t backslashes = 0;
  for (char c : arg) {
    if (c == '\\') {
      ++backslashes;
    } else if (c == '"') {
      out.append(backslashes * 2 + 1, '\\');
      out.push_back('"');
      backslashes = 0;
    } else {
      out.append(backslashes, '\\');
      out.push_back(c);
      backslashes = 0;
    }
  }
  out.append(backslashes * 2, '\\');
  out.push_back('"');
  return out;
}
#endif

int run_reader(const std::vector<std::string> &args,
               const std::filesystem::path &log_path) {
#if defined(_WIN32)
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hLog = CreateFileA(log_path.string().c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hLog == INVALID_HANDLE_VALUE) {
    return -1;
  }
  std::string cmdline = quote_win_arg(OCTULIP_FLIGHT_READER_BIN);
  for (const auto &a : args) {
    cmdline.push_back(' ');
    cmdline += quote_win_arg(a);
  }
  STARTUPINFOA si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = hLog;
  si.hStdError = hLog;
  PROCESS_INFORMATION pi{};
  std::vector<char> mutable_cmd(cmdline.begin(), cmdline.end());
  mutable_cmd.push_back('\0');
  const BOOL ok = CreateProcessA(OCTULIP_FLIGHT_READER_BIN, mutable_cmd.data(),
                                 nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                 nullptr, nullptr, &si, &pi);
  if (!ok) {
    CloseHandle(hLog);
    return -1;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  CloseHandle(hLog);
  return static_cast<int>(exit_code);
#else
  const pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    const int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
      dup2(fd, STDOUT_FILENO);
      dup2(fd, STDERR_FILENO);
      close(fd);
    }
    std::vector<char *> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(const_cast<char *>(OCTULIP_FLIGHT_READER_BIN));
    for (const auto &a : args) {
      argv.push_back(const_cast<char *>(a.c_str()));
    }
    argv.push_back(nullptr);
    execv(OCTULIP_FLIGHT_READER_BIN, argv.data());
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {
    return -1;
  }
  return normalize_exit_code(status);
#endif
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
  const std::vector<std::string> args = {
      dump_path.string(), "--run-id", "test_run",
      "--out-csv", csv_path.string(),
      "--out-duckdb", db_path.string(),
      "--out-parquet", parquet_path.string()};
#else
  const std::vector<std::string> args = {
      dump_path.string(), "--run-id", "test_run",
      "--out-csv", csv_path.string()};
#endif
  EXPECT_EQ(run_reader(args, log_path), 0) << read_text_file(log_path);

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

  EXPECT_EQ(run_reader({trunc_path.string()}, log_path), 4);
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

  EXPECT_EQ(run_reader({bad_path.string()}, log_path), 3);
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
  EXPECT_EQ(run_reader({bad_magic_path.string()}, log_path), 2);
  EXPECT_NE(read_text_file(log_path).find("Invalid magic"), std::string::npos);

  hdr.magic = kFlightDumpMagic;
  hdr.version = kFlightDumpVersion + 99;
  std::memcpy(buf.data(), &hdr, sizeof(hdr));
  write_binary(bad_ver_path, buf);
  EXPECT_EQ(run_reader({bad_ver_path.string()}, log_path), 2);
  EXPECT_NE(read_text_file(log_path).find("Unsupported version"),
            std::string::npos);
}

TEST(FlightDumpReaderIntegrity,
     CalibratedBlackBoxDumpDecodesFlightPoseToCsvAndDuckDb) {
  TempDir tmp("octulip_fdr_pose");
  const auto dump_path = tmp.path() / "pose_bb.bin";
  const auto csv_path = tmp.path() / "pose.csv";
  const auto db_path = tmp.path() / "pose.duckdb";
  const auto log_path = tmp.path() / "stdout.log";

  constexpr uint64_t kTscFreqHz = 3264000000ULL;
  using TestRecorder = FlightRecorder<64, 4096, 8, 50, 8>;
  auto recorder = std::make_unique<TestRecorder>();
  for (std::size_t i = 0; i < 80; ++i) {
    TelemetrySample s{};
    s.rdtscp = kTscFreqHz + static_cast<uint64_t>(i) * 1000000ULL;
    s.sequence_id = static_cast<uint64_t>(i + 1);
    s.epoch_id = 1u;
    s.mission_id = 3u;
    s.channel_id = 0u;
    s.flags = (i == 79) ? static_cast<uint16_t>(SampleFlags::CrashMarker) : 0u;
    s.reserved = kPayloadSchemaFlightPose;
    FlightPosePayload pose{};
    pose.pos_x = 1.5f + static_cast<float>(i) * 0.05f;
    pose.pos_y = -0.75f;
    pose.pos_z = 2.25f;
    pose.latency_ns = 31.5f;
    pose.cross_track_cm = 4.2f;
    pose.q3_edge_mask = 0x555u;
    pose.speed_mps = 3.1f;
    pose.missed_deadlines = 0u;
    std::memcpy(s.payload, &pose, sizeof(pose));
    (void)recorder->record(s);
  }

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(dump_path.string().c_str()));
  const std::size_t written = recorder->dump_blackbox(dumper, kTscFreqHz);
  dumper.close();
  ASSERT_EQ(written, sizeof(FlightDumpHeader) + 63u * sizeof(TelemetrySample));

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
  const std::vector<std::string> args = {
      dump_path.string(), "--run-id", "pose_run",
      "--out-csv", csv_path.string(),
      "--out-duckdb", db_path.string()};
#else
  const std::vector<std::string> args = {
      dump_path.string(), "--run-id", "pose_run",
      "--out-csv", csv_path.string()};
#endif
  EXPECT_EQ(run_reader(args, log_path), 0);

  const std::string log = read_text_file(log_path);
  EXPECT_NE(log.find("Valid / Bad     : 63 / 0"), std::string::npos);
  EXPECT_NE(log.find("calibrated (tsc_freq_hz=3264000000)"), std::string::npos);
  EXPECT_NE(log.find("RING_UNWRAPPED"), std::string::npos);
  EXPECT_NE(log.find("GUARD_SLOT"), std::string::npos);
  EXPECT_NE(log.find("FSYNCED"), std::string::npos);
  EXPECT_EQ(count_csv_data_rows(csv_path), 63u);

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
  ASSERT_TRUE(std::filesystem::exists(db_path));
  EXPECT_EQ(query_scalar_i64(db_path.string().c_str(),
                             "SELECT COUNT(*) FROM telemetry_frames "
                             "WHERE pos_x > 1.0 AND q3_edge_mask = 1365 "
                             "AND latency_p99_9_ns > 30.0;"),
            63);
  EXPECT_EQ(query_scalar_i64(db_path.string().c_str(),
                             "SELECT COUNT(*) FROM flight_state_events;"),
            1);
#endif
}

TEST(FlightDumpReaderIntegrity,
     ChunkedV2RecoversValidChunksAcrossTruncationAndBitFlip) {
  TempDir tmp("octulip_fdr_chunked");
  const auto valid_path = tmp.path() / "chunked_ok.bin";
  const auto trunc_path = tmp.path() / "chunked_trunc.bin";
  const auto flip_path = tmp.path() / "chunked_flip.bin";
  const auto csv_ok = tmp.path() / "ok.csv";
  const auto csv_trunc = tmp.path() / "trunc.csv";
  const auto csv_flip = tmp.path() / "flip.csv";
  const auto log_path = tmp.path() / "stdout.log";

  constexpr std::size_t kTotal = 192; // 3 chunks of 64 samples
  constexpr std::size_t kChunkSamples = 64;
  std::vector<TelemetrySample> samples(kTotal);
  for (std::size_t i = 0; i < kTotal; ++i) {
    samples[i].rdtscp = 5000000ULL + static_cast<uint64_t>(i) * 2000ULL;
    samples[i].sequence_id = static_cast<uint64_t>(i + 1);
    samples[i].mission_id = 9u;
    samples[i].reserved = kPayloadSchemaFlightPose;
    FlightPosePayload pose{};
    pose.pos_x = static_cast<float>(i);
    std::memcpy(samples[i].payload, &pose, sizeof(pose));
  }

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(valid_path.string().c_str()));
  const auto span = std::as_bytes(std::span<const TelemetrySample>{samples});
  const std::size_t written =
      dumper.dump_span_chunked(span, 3264000000ULL, kChunkSamples);
  dumper.close();
  ASSERT_EQ(written, sizeof(FlightDumpHeader) +
                         3u * sizeof(FlightChunkHeader) + span.size());

  // 1) Intact 3-chunk dump -> exit 0, 192/0, 3/3 valid
  EXPECT_EQ(run_reader({valid_path.string(), "--out-csv", csv_ok.string()},
                       log_path),
            0);
  const std::string log_ok = read_text_file(log_path);
  EXPECT_NE(log_ok.find("Valid / Bad     : 192 / 0"), std::string::npos);
  EXPECT_NE(log_ok.find("Chunks          : 3/3 valid (corrupt=0)"),
            std::string::npos);
  EXPECT_EQ(count_csv_data_rows(csv_ok), 192u);

  // 2) Truncate mid-chunk-3 -> exit 4, recover 128/64
  auto trunc_bytes = read_binary(valid_path);
  trunc_bytes.resize(trunc_bytes.size() - 200);
  write_binary(trunc_path, trunc_bytes);
  EXPECT_EQ(run_reader({trunc_path.string(), "--out-csv", csv_trunc.string()},
                       log_path),
            4);
  const std::string log_trunc = read_text_file(log_path);
  EXPECT_NE(log_trunc.find("Valid / Bad     : 128 / 64"), std::string::npos);
  EXPECT_EQ(count_csv_data_rows(csv_trunc), 128u);

  // 3) Flip 1 bit inside chunk 1 payload -> exit 3, recover chunks 0 & 2 (128/64)
  auto flip_bytes = read_binary(valid_path);
  const std::size_t chunk1_payload_off =
      sizeof(FlightDumpHeader) +
      (sizeof(FlightChunkHeader) + kChunkSamples * sizeof(TelemetrySample)) +
      sizeof(FlightChunkHeader) + 25;
  flip_bytes[chunk1_payload_off] ^= std::byte{0x04};
  write_binary(flip_path, flip_bytes);
  EXPECT_EQ(run_reader({flip_path.string(), "--out-csv", csv_flip.string()},
                       log_path),
            3);
  const std::string log_flip = read_text_file(log_path);
  EXPECT_NE(log_flip.find("Valid / Bad     : 128 / 64"), std::string::npos);
  EXPECT_NE(log_flip.find("Chunks          : 2/3 valid (corrupt=1)"),
            std::string::npos);
  EXPECT_EQ(count_csv_data_rows(csv_flip), 128u);
}

namespace {

uint32_t test_crc32_ieee(const std::byte *data, std::size_t len) noexcept {
  uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < len; ++i) {
    crc ^= static_cast<uint8_t>(data[i]);
    for (int b = 0; b < 8; ++b) {
      const uint32_t mask = -(crc & 1u);
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

uint32_t read_le32(const std::byte *p) noexcept {
  uint32_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

uint64_t read_le64(const std::byte *p) noexcept {
  uint64_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

bool decode_pb_varint(const std::vector<std::byte> &buf, std::size_t &off,
                      uint64_t &out) noexcept {
  out = 0;
  int shift = 0;
  while (off < buf.size() && shift < 64) {
    const uint8_t byte = static_cast<uint8_t>(buf[off++]);
    out |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
    if ((byte & 0x80u) == 0) {
      return true;
    }
    shift += 7;
  }
  return false;
}

bool bytes_contain_ascii(const std::vector<std::byte> &haystack,
                         const std::string &needle) {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  const auto *h = reinterpret_cast<const char *>(haystack.data());
  const std::string_view sv(h, haystack.size());
  return sv.find(needle) != std::string_view::npos;
}

void write_rich_dump(const std::filesystem::path &dump_path,
                     uint64_t tsc_freq_hz) {
  std::vector<TelemetrySample> samples;
  samples.reserve(10);
  for (std::size_t i = 0; i < 8; ++i) {
    TelemetrySample s{};
    s.rdtscp = 10000000ULL + static_cast<uint64_t>(i) * 5000000ULL;
    s.sequence_id = static_cast<uint64_t>(i + 1);
    s.epoch_id = 1u;
    s.mission_id = 7u;
    s.channel_id = 0u;
    s.flags = 0u;
    if (i == 4) {
      s.flags |= static_cast<uint16_t>(SampleFlags::ShieldActive);
    }
    if (i == 7) {
      s.flags |= static_cast<uint16_t>(SampleFlags::CrashMarker);
    }
    s.reserved = kPayloadSchemaFlightPose;
    FlightPosePayload pose{};
    pose.pos_x = static_cast<float>(i) * 0.5f;
    pose.pos_y = static_cast<float>(i) * 0.25f;
    pose.pos_z = 2.0f + static_cast<float>(i) * 0.1f;
    pose.latency_ns = 42.5f + static_cast<float>(i);
    pose.cross_track_cm = 1.5f * static_cast<float>(i);
    pose.q3_edge_mask = 0xAAu;
    pose.speed_mps = 4.0f + static_cast<float>(i) * 0.2f;
    pose.missed_deadlines = (i >= 5) ? 1u : 0u;
    std::memcpy(s.payload, &pose, sizeof(pose));
    samples.push_back(s);
  }
  {
    TelemetrySample m{};
    m.rdtscp = 50000000ULL;
    m.sequence_id = 9u;
    m.epoch_id = 1u;
    m.mission_id = 7u;
    m.reserved = octulip::ext::flight::kPayloadSchemaCoreMetrics;
    octulip::ext::flight::CoreMetricsPayload cm{};
    cm.orders_processed = 12345u;
    cm.petal_slab_utilization_pct = 37.5f;
    cm.buffer_shield_hwm_pct = 62.5f;
    cm.lob_throughput_m_ord_s = 1.8f;
    cm.latency_p99_9_ns = 88.0f;
    std::memcpy(m.payload, &cm, sizeof(cm));
    samples.push_back(m);
  }
  {
    TelemetrySample st{};
    st.rdtscp = 55000000ULL;
    st.sequence_id = 10u;
    st.epoch_id = 1u;
    st.mission_id = 7u;
    st.reserved = octulip::ext::flight::kPayloadSchemaFlightState;
    octulip::ext::flight::FlightStatePayload fs{};
    fs.drone_id = 2u;
    fs.cargo_state = 1u;
    fs.checkpoint_id = 4u;
    fs.alt_m = 3.2f;
    fs.err_cm = 1.1f;
    std::memcpy(st.payload, &fs, sizeof(fs));
    samples.push_back(st);
  }

  CrashDumper dumper;
  ASSERT_TRUE(dumper.open_file(dump_path.string().c_str()));
  const auto span = std::as_bytes(std::span<const TelemetrySample>{samples});
  const std::size_t written =
      dumper.dump_span_chunked(span, tsc_freq_hz, samples.size());
  dumper.close();
  ASSERT_GT(written, sizeof(FlightDumpHeader) + span.size());
}

} // namespace

TEST(FlightDumpReaderIntegrity, McapExportValidMagicCrcAndFoxglovePoseChannel) {
  TempDir tmp("octulip_fdr_mcap");
  const auto dump_path = tmp.path() / "rich.bin";
  const auto mcap_path = tmp.path() / "flight.mcap";
  const auto json_path = tmp.path() / "summary.json";
  const auto log_path = tmp.path() / "stdout.log";

  write_rich_dump(dump_path, 3264000000ULL);
  ASSERT_EQ(run_reader({dump_path.string(), "--run-id", "mcap_run",
                        "--out-mcap", mcap_path.string(),
                        "--out-json", json_path.string()},
                       log_path),
            0)
      << read_text_file(log_path);

  const auto bytes = read_binary(mcap_path);
  static constexpr std::array<uint8_t, 8> kMcapMagic = {
      0x89, 0x4D, 0x43, 0x41, 0x50, 0x30, 0x0D, 0x0A};
  ASSERT_GE(bytes.size(), 16u);
  for (std::size_t i = 0; i < 8; ++i) {
    EXPECT_EQ(static_cast<uint8_t>(bytes[i]), kMcapMagic[i]);
    EXPECT_EQ(static_cast<uint8_t>(bytes[bytes.size() - 8 + i]), kMcapMagic[i]);
  }

  // Walk MCAP v0 records and verify Chunk CRC, DataEnd CRC, channels & Footer.
  std::size_t off = 8;
  const std::size_t end = bytes.size() - 8;
  bool saw_header = false;
  bool saw_chunk = false;
  bool saw_data_end = false;
  bool saw_footer = false;
  std::size_t schema_count = 0;
  std::size_t channel_count = 0;

  while (off < end) {
    ASSERT_LE(off + 9, end);
    const uint8_t opcode = static_cast<uint8_t>(bytes[off]);
    const uint64_t body_len = read_le64(bytes.data() + off + 1);
    const std::size_t body_off = off + 9;
    ASSERT_LE(body_off + body_len, end);

    if (opcode == 0x01) {
      saw_header = true;
    } else if (opcode == 0x03) {
      ++schema_count;
    } else if (opcode == 0x04) {
      ++channel_count;
    } else if (opcode == 0x06) {
      // Chunk: start(8)+end(8)+uncomp_size(8)+uncomp_crc(4)+comp_str+records_len(8)+records
      saw_chunk = true;
      ASSERT_GE(body_len, 40u);
      const uint64_t uncomp_size = read_le64(bytes.data() + body_off + 16);
      const uint32_t uncomp_crc = read_le32(bytes.data() + body_off + 24);
      const uint32_t comp_len = read_le32(bytes.data() + body_off + 28);
      EXPECT_EQ(comp_len, 0u);
      const std::size_t rec_len_off = body_off + 32 + comp_len;
      ASSERT_LE(rec_len_off + 8, body_off + body_len);
      const uint64_t rec_len = read_le64(bytes.data() + rec_len_off);
      EXPECT_EQ(rec_len, uncomp_size);
      ASSERT_LE(rec_len_off + 8 + rec_len, body_off + body_len);
      const uint32_t actual_crc = test_crc32_ieee(
          bytes.data() + rec_len_off + 8, static_cast<std::size_t>(rec_len));
      EXPECT_EQ(actual_crc, uncomp_crc);
    } else if (opcode == 0x0F) {
      saw_data_end = true;
      ASSERT_EQ(body_len, 4u);
      const uint32_t data_crc = read_le32(bytes.data() + body_off);
      const uint32_t actual_crc = test_crc32_ieee(bytes.data() + 8, off - 8);
      EXPECT_EQ(actual_crc, data_crc);
    } else if (opcode == 0x02) {
      saw_footer = true;
      ASSERT_EQ(body_len, 20u);
    }
    off = body_off + static_cast<std::size_t>(body_len);
  }
  EXPECT_EQ(off, end);
  EXPECT_TRUE(saw_header);
  EXPECT_TRUE(saw_chunk);
  EXPECT_TRUE(saw_data_end);
  EXPECT_TRUE(saw_footer);
  EXPECT_EQ(schema_count, 5u);
  EXPECT_EQ(channel_count, 5u);

  EXPECT_TRUE(bytes_contain_ascii(bytes, "/octulip/pose"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "/octulip/metrics"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "/octulip/state"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "/octulip/events"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "/octulip/foxglove_pose"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "foxglove.PosesInFrame"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "DeadlineMiss"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "ShieldActive"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "CrashMarker"));

  const std::string json = read_text_file(json_path);
  EXPECT_NE(json.find("\"status\": \"OK\""), std::string::npos);
  EXPECT_NE(json.find("\"valid_records\": 10"), std::string::npos);
  EXPECT_NE(json.find("\"run_id\": \"mcap_run\""), std::string::npos);
  EXPECT_NE(json.find("\"samples\""), std::string::npos);
}

TEST(FlightDumpReaderIntegrity, PftraceExportValidProtobufWireAndMarkers) {
  TempDir tmp("octulip_fdr_pftrace");
  const auto dump_path = tmp.path() / "rich_pf.bin";
  const auto pf_path = tmp.path() / "flight.pftrace";
  const auto log_path = tmp.path() / "stdout.log";

  write_rich_dump(dump_path, 3264000000ULL);
  ASSERT_EQ(run_reader({dump_path.string(), "--run-id", "pf_run",
                        "--out-pftrace", pf_path.string()},
                       log_path),
            0)
      << read_text_file(log_path);

  const auto bytes = read_binary(pf_path);
  ASSERT_GT(bytes.size(), 64u);

  // Verify top-level Trace message consists strictly of field 1 (wire type 2) TracePacket records.
  std::size_t off = 0;
  std::size_t packet_count = 0;
  while (off < bytes.size()) {
    uint64_t tag = 0;
    ASSERT_TRUE(decode_pb_varint(bytes, off, tag));
    const uint64_t field = tag >> 3;
    const uint64_t wire = tag & 0x7u;
    EXPECT_EQ(field, 1u);
    EXPECT_EQ(wire, 2u);
    uint64_t len = 0;
    ASSERT_TRUE(decode_pb_varint(bytes, off, len));
    ASSERT_LE(off + len, bytes.size());
    off += static_cast<std::size_t>(len);
    ++packet_count;
  }
  EXPECT_EQ(off, bytes.size());
  EXPECT_GE(packet_count, 10u);

  EXPECT_TRUE(bytes_contain_ascii(bytes, "HotPlane::ControlLoop"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "ColdPlane::Telemetry"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "latency_ns"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "cross_track_cm"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "buffer_shield_hwm_pct"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "DeadlineMiss"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "ShieldActive"));
  EXPECT_TRUE(bytes_contain_ascii(bytes, "CrashMarker"));
}

TEST(FlightDumpReaderIntegrity,
     ExportersHandleLegacyZeroTscAndTruncatedPrefix) {
  TempDir tmp("octulip_fdr_legacy");
  const auto dump_path = tmp.path() / "legacy_zero_tsc.bin";
  const auto trunc_path = tmp.path() / "trunc_prefix.bin";
  const auto mcap_path = tmp.path() / "legacy.mcap";
  const auto pf_path = tmp.path() / "legacy.pftrace";
  const auto json_path = tmp.path() / "legacy.json";
  const auto log_path = tmp.path() / "stdout.log";

  write_rich_dump(dump_path, 0ULL);
  ASSERT_EQ(run_reader({dump_path.string(), "--run-id", "legacy_run",
                        "--out-mcap", mcap_path.string(),
                        "--out-pftrace", pf_path.string(),
                        "--out-json", json_path.string()},
                       log_path),
            0)
      << read_text_file(log_path);

  const std::string log = read_text_file(log_path);
  EXPECT_NE(log.find("tsc_freq_hz == 0"), std::string::npos);
  EXPECT_TRUE(std::filesystem::exists(mcap_path));
  EXPECT_TRUE(std::filesystem::exists(pf_path));
  EXPECT_NE(read_text_file(json_path).find("\"tsc_freq_hz\": 0"),
            std::string::npos);

  // Truncated v1 dump should still export valid prefix records with exit code 4.
  auto v1_dump = tmp.path() / "v1_ok.bin";
  write_valid_dump(v1_dump, 6);
  auto bytes = read_binary(v1_dump);
  bytes.resize(bytes.size() - 5);
  write_binary(trunc_path, bytes);

  const auto mcap_t = tmp.path() / "trunc.mcap";
  const auto pf_t = tmp.path() / "trunc.pftrace";
  const auto json_t = tmp.path() / "trunc.json";
  EXPECT_EQ(run_reader({trunc_path.string(), "--out-mcap", mcap_t.string(),
                        "--out-pftrace", pf_t.string(),
                        "--out-json", json_t.string()},
                       log_path),
            4);
  EXPECT_TRUE(std::filesystem::exists(mcap_t));
  EXPECT_TRUE(std::filesystem::exists(pf_t));
  const std::string tjson = read_text_file(json_t);
  EXPECT_NE(tjson.find("\"truncated\": true"), std::string::npos);
  EXPECT_NE(tjson.find("\"status\": \"TRUNCATED\""), std::string::npos);
}
