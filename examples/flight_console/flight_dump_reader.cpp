// ============================================================================
// examples/flight_console/flight_dump_reader.cpp
// Standalone offline black-box reader & exporter for Octulip flight_dump.bin.
// Zero runtime dependency on octulip-core; reuses header-only POD structs and
// signal-safe compute_fnv1a64() from octulip/ext/crash_dumper.hpp.
// ============================================================================

#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/telemetry_sample.hpp"
#include "octulip/ext/trace_exporters.hpp"

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
#include <duckdb.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using octulip::ext::flight::CoreMetricsPayload;
using octulip::ext::flight::FlightChunkHeader;
using octulip::ext::flight::FlightDumpHeader;
using octulip::ext::flight::FlightPosePayload;
using octulip::ext::flight::FlightStatePayload;
using octulip::ext::flight::SampleFlags;
using octulip::ext::flight::TelemetrySample;
using octulip::ext::flight::compute_fnv1a64;
using octulip::ext::flight::compute_fnv1a64_update;
using octulip::ext::flight::kDefaultTelemetrySampleSize;
using octulip::ext::flight::kFlightChunkMagic;
using octulip::ext::flight::kFlightDumpFlagChunked;
using octulip::ext::flight::kFlightDumpFlagFsynced;
using octulip::ext::flight::kFlightDumpFlagGuardSlot;
using octulip::ext::flight::kFlightDumpFlagRingUnwrapped;
using octulip::ext::flight::kFlightDumpMagic;
using octulip::ext::flight::kFlightDumpVersion;
using octulip::ext::flight::kFlightDumpVersionChunked;
using octulip::ext::flight::kPayloadSchemaCoreMetrics;
using octulip::ext::flight::kPayloadSchemaFlightPose;
using octulip::ext::flight::kPayloadSchemaFlightState;

// Overflow-safe raw TSC cycles -> calibrated nanoseconds conversion.
// Falls back to raw_rdtscp when tsc_freq_hz == 0 (legacy v1 dumps).
[[nodiscard]] inline uint64_t
sample_timestamp_ns(uint64_t raw_rdtscp, uint64_t tsc_freq_hz) noexcept {
  if (tsc_freq_hz == 0) {
    return raw_rdtscp;
  }
  const uint64_t sec = raw_rdtscp / tsc_freq_hz;
  const uint64_t rem = raw_rdtscp % tsc_freq_hz;
  return sec * 1000000000ULL + (rem * 1000000000ULL) / tsc_freq_hz;
}

constexpr int kExitOk = 0;
constexpr int kExitIoOrUsage = 1;
constexpr int kExitBadHeader = 2;
constexpr int kExitChecksumMismatch = 3;
constexpr int kExitTruncated = 4;
constexpr int kExitExportError = 5;

struct CliOptions {
  std::string input_path;
  std::string out_csv;
  std::string out_duckdb;
  std::string out_parquet;
  std::string out_mcap;
  std::string out_pftrace;
  std::string out_json;
  std::string run_id;
  bool show_help{false};
};

struct ParsedDump {
  FlightDumpHeader header{};
  bool header_ok{false};
  bool chunked{false};
  bool truncated{false};
  bool checksum_ok{false};
  std::string header_error;
  std::size_t file_bytes{0};
  std::size_t actual_payload_bytes{0};
  std::size_t expected_samples{0};
  std::size_t complete_samples{0};
  std::size_t trailing_partial_bytes{0};
  std::size_t total_chunks{0};
  std::size_t valid_chunks{0};
  std::size_t corrupt_chunks{0};
  std::size_t valid_records{0};
  std::size_t bad_records{0};
  uint64_t computed_fnv1a64{0};
  uint64_t min_mono_ns{0};
  uint64_t max_mono_ns{0};
  bool has_critical{false};
  TelemetrySample last_critical{};
  std::vector<TelemetrySample> samples;
};

[[nodiscard]] inline double finite_or_zero(float v) noexcept {
  return std::isfinite(v) ? static_cast<double>(v) : 0.0;
}

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
[[nodiscard]] inline const char *cargo_state_name(uint32_t state) noexcept {
  switch (state) {
  case 1u:
    return "CARRYING";
  case 2u:
    return "DROPPED";
  default:
    return "EMPTY";
  }
}
#endif

[[nodiscard]] std::string format_hex64(uint64_t value) {
  std::ostringstream oss;
  oss << "0x" << std::hex << std::setfill('0') << std::setw(16) << value;
  return oss.str();
}

[[nodiscard]] std::string format_payload_hex(const uint8_t (&payload)[32]) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.resize(64);
  for (std::size_t i = 0; i < 32; ++i) {
    out[i * 2] = kHex[(payload[i] >> 4) & 0x0F];
    out[i * 2 + 1] = kHex[payload[i] & 0x0F];
  }
  return out;
}

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
[[nodiscard]] std::string escape_sql_literal(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (char ch : value) {
    if (ch == '\'') {
      out.push_back('\'');
    }
    out.push_back(ch);
  }
  return out;
}

[[nodiscard]] std::string normalize_sql_path(const std::string &path) {
  std::string normalized = path;
  std::replace(normalized.begin(), normalized.end(), '\\', '/');
  return escape_sql_literal(normalized);
}
#endif

[[nodiscard]] std::string csv_escape(std::string_view value) {
  const bool formula_guard =
      !value.empty() &&
      (value.front() == '=' || value.front() == '+' || value.front() == '-' ||
       value.front() == '@' || value.front() == '\t' || value.front() == '\r');
  const bool needs_quotes =
      formula_guard || value.find_first_of(",\"\r\n") != std::string_view::npos;
  if (!needs_quotes) {
    return std::string(value);
  }
  std::string out;
  out.reserve(value.size() + (needs_quotes ? 2 : 0) + (formula_guard ? 1 : 0));
  if (needs_quotes) {
    out.push_back('"');
  }
  if (formula_guard) {
    out.push_back('\'');
  }
  for (char ch : value) {
    if (ch == '"') {
      out.push_back('"');
    }
    out.push_back(ch);
  }
  if (needs_quotes) {
    out.push_back('"');
  }
  return out;
}

[[nodiscard]] bool is_critical_sample(const TelemetrySample &sample) noexcept {
  constexpr uint16_t kCriticalMask =
      static_cast<uint16_t>(SampleFlags::CrashMarker) |
      static_cast<uint16_t>(SampleFlags::ShieldActive) |
      static_cast<uint16_t>(SampleFlags::MissionDone);
  return (sample.flags & kCriticalMask) != 0;
}

[[nodiscard]] std::string sample_flags_label(uint16_t flags) {
  if (flags == 0) {
    return "None";
  }
  std::string out;
  auto append_flag = [&](SampleFlags flag, const char *name) {
    if ((flags & static_cast<uint16_t>(flag)) != 0) {
      if (!out.empty()) {
        out.push_back('|');
      }
      out.append(name);
    }
  };
  append_flag(SampleFlags::EpochStart, "EpochStart");
  append_flag(SampleFlags::EpochEnd, "EpochEnd");
  append_flag(SampleFlags::ShieldActive, "ShieldActive");
  append_flag(SampleFlags::MissionDone, "MissionDone");
  append_flag(SampleFlags::CrashMarker, "CrashMarker");
  return out.empty() ? "Unknown" : out;
}

[[nodiscard]] bool parse_args(int argc, char **argv, CliOptions &opts,
                              std::string &error) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "-h" || arg == "--help") {
      opts.show_help = true;
      return true;
    }
    auto require_value = [&](std::string &target, const char *flag) -> bool {
      if (i + 1 >= argc) {
        error = std::string("Missing value for ") + flag;
        return false;
      }
      target = argv[++i];
      return true;
    };
    if (arg == "--out-csv") {
      if (!require_value(opts.out_csv, "--out-csv"))
        return false;
    } else if (arg == "--out-duckdb") {
      if (!require_value(opts.out_duckdb, "--out-duckdb"))
        return false;
    } else if (arg == "--out-parquet") {
      if (!require_value(opts.out_parquet, "--out-parquet"))
        return false;
    } else if (arg == "--out-mcap") {
      if (!require_value(opts.out_mcap, "--out-mcap"))
        return false;
    } else if (arg == "--out-pftrace") {
      if (!require_value(opts.out_pftrace, "--out-pftrace"))
        return false;
    } else if (arg == "--out-json") {
      if (!require_value(opts.out_json, "--out-json"))
        return false;
    } else if (arg == "--run-id") {
      if (!require_value(opts.run_id, "--run-id"))
        return false;
    } else if (!arg.empty() && arg[0] == '-') {
      error = "Unknown option: " + std::string(arg);
      return false;
    } else if (opts.input_path.empty()) {
      opts.input_path = std::string(arg);
    } else {
      error = "Unexpected positional argument: " + std::string(arg);
      return false;
    }
  }
  if (!opts.show_help && opts.input_path.empty()) {
    error = "Missing input file <flight_dump.bin>";
    return false;
  }
  if (opts.run_id.empty() && !opts.input_path.empty()) {
    opts.run_id = std::filesystem::path(opts.input_path).stem().string();
    if (opts.run_id.empty()) {
      opts.run_id = "flight_dump";
    }
  }
  return true;
}

void print_usage(const char *prog) {
  std::cout << "Usage: " << prog << " <flight_dump.bin> [options]\n"
            << "Options:\n"
            << "  --out-csv <path>      Export verified records to CSV\n"
            << "  --out-duckdb <path>   Export to 5-table DuckDB database\n"
            << "  --out-parquet <path>  Export to Parquet (ZSTD compression)\n"
            << "  --out-mcap <path>     Export uncompressed MCAP v0 trace\n"
            << "  --out-pftrace <path>  Export Perfetto .pftrace protobuf\n"
            << "  --out-json <path>     Export machine-readable summary JSON\n"
            << "  --run-id <id>         Run identifier (default: file stem)\n"
            << "  -h, --help            Show this help message\n";
}

[[nodiscard]] bool read_binary_file(const std::string &path,
                                    std::vector<std::byte> &out_bytes,
                                    std::string &error) {
  constexpr std::size_t kMaxDumpBytes = 256ULL * 1024ULL * 1024ULL;
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    error = "Failed to open input file: " + path;
    return false;
  }
  const auto end_pos = in.tellg();
  if (end_pos < 0) {
    error = "Failed to determine file size: " + path;
    return false;
  }
  if (static_cast<uint64_t>(end_pos) > kMaxDumpBytes) {
    error = "Input file exceeds maximum supported size: " + path;
    return false;
  }
  const auto size = static_cast<std::size_t>(end_pos);
  try {
    out_bytes.resize(size);
  } catch (...) {
    error = "Failed to allocate input buffer: " + path;
    return false;
  }
  in.seekg(0, std::ios::beg);
  if (size > 0 &&
      !in.read(reinterpret_cast<char *>(out_bytes.data()),
               static_cast<std::streamsize>(size))) {
    error = "Failed to read input file: " + path;
    return false;
  }
  return true;
}

[[nodiscard]] ParsedDump inspect_dump(const std::vector<std::byte> &bytes) {
  ParsedDump result;
  result.file_bytes = bytes.size();
  if (bytes.size() < sizeof(FlightDumpHeader)) {
    result.header_error = "File smaller than 64-byte FlightDumpHeader";
    return result;
  }

  std::memcpy(&result.header, bytes.data(), sizeof(FlightDumpHeader));
  if (result.header.magic != kFlightDumpMagic) {
    result.header_error = "Invalid magic: expected " +
                          format_hex64(kFlightDumpMagic) + ", got " +
                          format_hex64(result.header.magic);
    return result;
  }
  if (result.header.version != kFlightDumpVersion &&
      result.header.version != kFlightDumpVersionChunked) {
    result.header_error = "Unsupported version: expected " +
                          std::to_string(kFlightDumpVersion) + " or " +
                          std::to_string(kFlightDumpVersionChunked) + ", got " +
                          std::to_string(result.header.version);
    return result;
  }
  if (result.header.sample_size != kDefaultTelemetrySampleSize ||
      result.header.sample_size != sizeof(TelemetrySample)) {
    result.header_error = "Unsupported sample_size: expected " +
                          std::to_string(kDefaultTelemetrySampleSize) +
                          ", got " + std::to_string(result.header.sample_size);
    return result;
  }
  result.header_ok = true;
  result.chunked = (result.header.version == kFlightDumpVersionChunked);

  const std::byte *payload_ptr = bytes.data() + sizeof(FlightDumpHeader);
  result.actual_payload_bytes = bytes.size() - sizeof(FlightDumpHeader);

  if (result.chunked) {
    result.expected_samples = static_cast<std::size_t>(result.header.sample_count);
    uint64_t min_ns = std::numeric_limits<uint64_t>::max();
    uint64_t max_ns = 0;
    uint64_t running_hash = 14695981039346656037ULL;
    std::size_t offset = sizeof(FlightDumpHeader);

    while (offset < bytes.size()) {
      const std::size_t remaining = bytes.size() - offset;
      if (remaining < sizeof(FlightChunkHeader)) {
        result.truncated = true;
        result.trailing_partial_bytes = remaining;
        break;
      }

      FlightChunkHeader chdr{};
      std::memcpy(&chdr, bytes.data() + offset, sizeof(chdr));
      if (chdr.magic != kFlightChunkMagic || chdr.sample_count == 0 ||
          chdr.payload_bytes !=
              static_cast<uint64_t>(chdr.sample_count) *
                  sizeof(TelemetrySample)) {
        result.truncated = true;
        ++result.corrupt_chunks;
        ++result.total_chunks;
        result.trailing_partial_bytes = remaining;
        break;
      }

      const std::size_t after_hdr = remaining - sizeof(FlightChunkHeader);
      if (after_hdr < chdr.payload_bytes) {
        result.truncated = true;
        result.trailing_partial_bytes = after_hdr;
        ++result.total_chunks;
        break;
      }

      const std::byte *chunk_payload =
          bytes.data() + offset + sizeof(FlightChunkHeader);
      const uint64_t chunk_hash =
          compute_fnv1a64(chunk_payload, chdr.payload_bytes);
      ++result.total_chunks;

      if (chunk_hash == chdr.checksum_fnv1a64) {
        ++result.valid_chunks;
        running_hash = compute_fnv1a64_update(running_hash, chunk_payload,
                                              chdr.payload_bytes);
        for (uint32_t i = 0; i < chdr.sample_count; ++i) {
          TelemetrySample sample{};
          std::memcpy(&sample,
                      chunk_payload + static_cast<std::size_t>(i) *
                                          sizeof(TelemetrySample),
                      sizeof(TelemetrySample));
          result.samples.push_back(sample);
          const uint64_t ts_ns =
              sample_timestamp_ns(sample.rdtscp, result.header.tsc_freq_hz);
          min_ns = std::min(min_ns, ts_ns);
          max_ns = std::max(max_ns, ts_ns);
          if (is_critical_sample(sample)) {
            result.has_critical = true;
            result.last_critical = sample;
          }
        }
        result.valid_records += chdr.sample_count;
      } else {
        // Isolate corrupt chunk and continue recovering subsequent valid chunks.
        ++result.corrupt_chunks;
        result.bad_records += chdr.sample_count;
      }

      offset += sizeof(FlightChunkHeader) + chdr.payload_bytes;
    }

    if (result.actual_payload_bytes != result.header.payload_bytes) {
      result.truncated = true;
    }
    const std::size_t accounted = result.valid_records + result.bad_records;
    if (result.expected_samples > accounted) {
      result.bad_records += (result.expected_samples - accounted);
    }
    result.complete_samples = result.valid_records;
    result.computed_fnv1a64 = running_hash;
    result.checksum_ok =
        (result.corrupt_chunks == 0) && !result.truncated &&
        (result.computed_fnv1a64 == result.header.checksum_fnv1a64);

    if (!result.samples.empty()) {
      result.min_mono_ns = min_ns;
      result.max_mono_ns = max_ns;
      if (!result.has_critical) {
        result.last_critical = result.samples.back();
      }
    }
    return result;
  }

  result.expected_samples =
      static_cast<std::size_t>(result.header.payload_bytes /
                               result.header.sample_size);
  result.complete_samples =
      result.actual_payload_bytes / sizeof(TelemetrySample);
  result.trailing_partial_bytes =
      result.actual_payload_bytes % sizeof(TelemetrySample);

  const bool size_mismatch =
      (result.actual_payload_bytes != result.header.payload_bytes);
  const bool header_count_mismatch =
      (result.header.sample_count != result.expected_samples) ||
      ((result.header.payload_bytes % result.header.sample_size) != 0);
  result.truncated =
      size_mismatch || (result.trailing_partial_bytes != 0) ||
      header_count_mismatch;

  result.computed_fnv1a64 =
      compute_fnv1a64(payload_ptr, result.actual_payload_bytes);
  result.checksum_ok =
      (result.computed_fnv1a64 == result.header.checksum_fnv1a64);

  result.samples.reserve(result.complete_samples);
  uint64_t min_ns = std::numeric_limits<uint64_t>::max();
  uint64_t max_ns = 0;

  for (std::size_t i = 0; i < result.complete_samples; ++i) {
    TelemetrySample sample{};
    std::memcpy(&sample, payload_ptr + i * sizeof(TelemetrySample),
                sizeof(TelemetrySample));
    result.samples.push_back(sample);
    const uint64_t ts_ns =
        sample_timestamp_ns(sample.rdtscp, result.header.tsc_freq_hz);
    min_ns = std::min(min_ns, ts_ns);
    max_ns = std::max(max_ns, ts_ns);
    if (is_critical_sample(sample)) {
      result.has_critical = true;
      result.last_critical = sample;
    }
  }

  if (!result.samples.empty()) {
    result.min_mono_ns = min_ns;
    result.max_mono_ns = max_ns;
    if (!result.has_critical) {
      result.last_critical = result.samples.back();
    }
  }

  if (result.checksum_ok && !result.truncated) {
    result.valid_records = result.complete_samples;
    result.bad_records = 0;
  } else {
    const std::size_t expected_total =
        std::max(result.expected_samples, result.complete_samples);
    const std::size_t missing_samples =
        (expected_total > result.complete_samples
             ? expected_total - result.complete_samples
             : 0);
    const std::size_t missing_or_partial = std::max(
        missing_samples,
        result.trailing_partial_bytes > 0 ? std::size_t{1} : std::size_t{0});
    if (!result.checksum_ok) {
      result.valid_records = 0;
      result.bad_records = result.complete_samples + missing_or_partial;
    } else {
      result.valid_records = result.complete_samples;
      result.bad_records = missing_or_partial;
    }
  }

  return result;
}

[[nodiscard]] bool write_csv_export(const std::string &path,
                                    const std::string &run_id,
                                    const ParsedDump &dump,
                                    std::string &error) {
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) {
    error = "Failed to open CSV output: " + path;
    return false;
  }
  out << "run_id,seq_no,mono_ns,epoch_id,mission_id,channel_id,flags,fnv1a_64,"
         "payload_hex,schema_id,pos_x,pos_y,pos_z,lat_ns,err_cm,q3_mask\n";
  const std::string escaped_run = csv_escape(run_id);
  for (const auto &s : dump.samples) {
    const uint64_t sample_hash =
        compute_fnv1a64(reinterpret_cast<const std::byte *>(&s), sizeof(s));
    const uint64_t ts_ns =
        sample_timestamp_ns(s.rdtscp, dump.header.tsc_freq_hz);
    double pos_x = 0.0, pos_y = 0.0, pos_z = 0.0, lat_ns = 0.0, err_cm = 0.0;
    uint32_t q3_mask = 0u;
    if (s.reserved == kPayloadSchemaFlightPose) {
      FlightPosePayload p{};
      std::memcpy(&p, s.payload, sizeof(p));
      pos_x = finite_or_zero(p.pos_x);
      pos_y = finite_or_zero(p.pos_y);
      pos_z = finite_or_zero(p.pos_z);
      lat_ns = finite_or_zero(p.latency_ns);
      err_cm = finite_or_zero(p.cross_track_cm);
      q3_mask = p.q3_edge_mask;
    } else if (s.reserved == kPayloadSchemaCoreMetrics) {
      CoreMetricsPayload m{};
      std::memcpy(&m, s.payload, sizeof(m));
      lat_ns = finite_or_zero(m.latency_p99_9_ns);
    }
    out << escaped_run << ',' << s.sequence_id << ',' << ts_ns << ','
        << s.epoch_id << ',' << s.mission_id << ',' << s.channel_id << ','
        << s.flags << ',' << format_hex64(sample_hash) << ','
        << format_payload_hex(s.payload) << ',' << s.reserved << ',' << pos_x
        << ',' << pos_y << ',' << pos_z << ',' << lat_ns << ',' << err_cm << ','
        << q3_mask << '\n';
  }
  out.flush();
  if (!out) {
    error = "Failed while writing CSV output: " + path;
    return false;
  }
  return true;
}

#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
class DuckDbSession {
public:
  DuckDbSession() noexcept = default;
  ~DuckDbSession() noexcept { close(); }

  DuckDbSession(const DuckDbSession &) = delete;
  DuckDbSession &operator=(const DuckDbSession &) = delete;

  [[nodiscard]] bool open(const char *path, std::string &error) {
    if (duckdb_open(path, &db_) == DuckDBError) {
      error = "Failed to open DuckDB database";
      return false;
    }
    if (duckdb_connect(db_, &con_) == DuckDBError) {
      error = "Failed to connect to DuckDB database";
      close();
      return false;
    }
    return true;
  }

  [[nodiscard]] bool exec(const std::string &sql, std::string &error) const {
    duckdb_result res{};
    const auto state = duckdb_query(con_, sql.c_str(), &res);
    if (state == DuckDBError) {
      const char *msg = duckdb_result_error(&res);
      error = msg ? msg : "DuckDB query failed";
      duckdb_destroy_result(&res);
      return false;
    }
    duckdb_destroy_result(&res);
    return true;
  }

private:
  void close() noexcept {
    if (con_) {
      duckdb_disconnect(&con_);
      con_ = nullptr;
    }
    if (db_) {
      duckdb_close(&db_);
      db_ = nullptr;
    }
  }

  duckdb_database db_{nullptr};
  duckdb_connection con_{nullptr};
};

[[nodiscard]] bool export_duckdb_and_parquet(const CliOptions &opts,
                                             const ParsedDump &dump,
                                             std::string &error) {
  if (opts.out_duckdb.empty() && opts.out_parquet.empty()) {
    return true;
  }
  if (!opts.out_duckdb.empty()) {
    std::error_code ec;
    std::filesystem::remove(opts.out_duckdb, ec);
  }

  DuckDbSession session;
  const char *db_target =
      opts.out_duckdb.empty() ? ":memory:" : opts.out_duckdb.c_str();
  if (!session.open(db_target, error)) {
    return false;
  }

  const std::string schema_sql = R"(
    SET threads TO 1;
    CREATE TABLE IF NOT EXISTS runs (
      run_id VARCHAR PRIMARY KEY,
      cpu_os VARCHAR,
      affinity VARCHAR,
      idle_policy VARCHAR,
      ws_flush_ms DOUBLE,
      git_commit VARCHAR,
      start_utc VARCHAR,
      end_utc VARCHAR
    );
    CREATE TABLE IF NOT EXISTS telemetry_frames (
      run_id VARCHAR,
      seq_no UBIGINT,
      mono_ns UBIGINT,
      epoch_id UBIGINT,
      orders_processed UBIGINT,
      petal_slab_utilization_pct DOUBLE,
      buffer_shield_hwm_pct DOUBLE,
      lob_throughput_m_ord_s DOUBLE,
      latency_p99_9_ns DOUBLE,
      lob_mode UINTEGER,
      shield_active UINTEGER,
      monotonic_ok UINTEGER,
      is_warmup UINTEGER,
      fnv1a_64 VARCHAR,
      schema_id UINTEGER,
      pos_x DOUBLE,
      pos_y DOUBLE,
      pos_z DOUBLE,
      cross_track_cm DOUBLE,
      q3_edge_mask UINTEGER,
      payload_hex VARCHAR
    );
    CREATE TABLE IF NOT EXISTS c2_events (
      run_id VARCHAR,
      event_id UBIGINT,
      parent_event_id UBIGINT,
      mono_ns UBIGINT,
      target_drone VARCHAR,
      command VARCHAR,
      status VARCHAR,
      fnv1a_64 VARCHAR
    );
    CREATE TABLE IF NOT EXISTS bridge_io_events (
      run_id VARCHAR,
      mono_ns UBIGINT,
      ws_send_us DOUBLE,
      flush_us DOUBLE,
      queue_depth UBIGINT
    );
    CREATE TABLE IF NOT EXISTS flight_state_events (
      run_id VARCHAR,
      mono_ns UBIGINT,
      drone_id VARCHAR,
      cargo_state VARCHAR,
      checkpoint_id UBIGINT,
      fnv1a_64 VARCHAR
    );
  )";
  if (!session.exec(schema_sql, error)) {
    return false;
  }

  const std::string run_sql = escape_sql_literal(opts.run_id);
  const std::string insert_run =
      "INSERT INTO runs VALUES ('" + run_sql +
      "', 'offline', 'flight_dump_reader', 'offline', 0.0, 'unknown', '', '');";
  if (!session.exec(insert_run, error)) {
    return false;
  }

  if (!dump.samples.empty()) {
    std::ostringstream batch;
    batch << "BEGIN TRANSACTION;\n";
    for (const auto &s : dump.samples) {
      const uint64_t sample_hash =
          compute_fnv1a64(reinterpret_cast<const std::byte *>(&s), sizeof(s));
      const uint32_t shield_flag =
          (s.flags & static_cast<uint16_t>(SampleFlags::ShieldActive)) ? 1u
                                                                       : 0u;
      const uint64_t ts_ns =
          sample_timestamp_ns(s.rdtscp, dump.header.tsc_freq_hz);
      const std::string phex = format_payload_hex(s.payload);
      const std::string shash = format_hex64(sample_hash);

      uint64_t orders_processed = 0;
      double slab_util = 0.0, hwm_pct = 0.0, tput_m_ord = 0.0, lat_ns = 0.0;
      uint32_t lob_mode = s.channel_id;
      uint32_t monotonic_ok = 1u;
      uint32_t is_warmup = 0u;
      double pos_x = 0.0, pos_y = 0.0, pos_z = 0.0, err_cm = 0.0;
      uint32_t q3_mask = 0u;

      if (s.reserved == kPayloadSchemaFlightPose) {
        FlightPosePayload p{};
        std::memcpy(&p, s.payload, sizeof(p));
        pos_x = finite_or_zero(p.pos_x);
        pos_y = finite_or_zero(p.pos_y);
        pos_z = finite_or_zero(p.pos_z);
        lat_ns = finite_or_zero(p.latency_ns);
        err_cm = finite_or_zero(p.cross_track_cm);
        q3_mask = p.q3_edge_mask;

        constexpr uint16_t kStateMask =
            static_cast<uint16_t>(SampleFlags::CrashMarker) |
            static_cast<uint16_t>(SampleFlags::EpochStart) |
            static_cast<uint16_t>(SampleFlags::MissionDone);
        if ((s.flags & kStateMask) != 0) {
          batch << "INSERT INTO flight_state_events VALUES ('" << run_sql
                << "', " << ts_ns << ", 'drone_" << s.channel_id << "', '"
                << sample_flags_label(s.flags) << "', " << s.sequence_id
                << ", '" << shash << "');\n";
        }
      } else if (s.reserved == kPayloadSchemaCoreMetrics) {
        CoreMetricsPayload m{};
        std::memcpy(&m, s.payload, sizeof(m));
        orders_processed = m.orders_processed;
        slab_util = finite_or_zero(m.petal_slab_utilization_pct);
        hwm_pct = finite_or_zero(m.buffer_shield_hwm_pct);
        tput_m_ord = finite_or_zero(m.lob_throughput_m_ord_s);
        lat_ns = finite_or_zero(m.latency_p99_9_ns);
        lob_mode = m.lob_mode;
        monotonic_ok = (m.flags_extra & 1u) ? 0u : 1u;
        is_warmup = (m.flags_extra & 2u) ? 1u : 0u;
      } else if (s.reserved == kPayloadSchemaFlightState) {
        FlightStatePayload fs{};
        std::memcpy(&fs, s.payload, sizeof(fs));
        pos_z = finite_or_zero(fs.alt_m);
        err_cm = finite_or_zero(fs.err_cm);
        batch << "INSERT INTO flight_state_events VALUES ('" << run_sql
              << "', " << ts_ns << ", 'drone_" << fs.drone_id << "', '"
              << cargo_state_name(fs.cargo_state) << "', " << fs.checkpoint_id
              << ", '" << shash << "');\n";
      }

      batch << "INSERT INTO telemetry_frames VALUES ('" << run_sql << "', "
            << s.sequence_id << ", " << ts_ns << ", " << s.epoch_id << ", "
            << orders_processed << ", " << slab_util << ", " << hwm_pct << ", "
            << tput_m_ord << ", " << lat_ns << ", " << lob_mode << ", "
            << shield_flag << ", " << monotonic_ok << ", " << is_warmup << ", '"
            << shash << "', " << s.reserved << ", " << pos_x << ", " << pos_y
            << ", " << pos_z << ", " << err_cm << ", " << q3_mask << ", '"
            << phex << "');\n";
    }
    batch << "COMMIT;\n";
    if (!session.exec(batch.str(), error)) {
      return false;
    }
  }

  if (!opts.out_parquet.empty()) {
    const std::string p_sql = normalize_sql_path(opts.out_parquet);
    const std::string copy_sql =
        "COPY (SELECT run_id, seq_no, mono_ns, epoch_id, orders_processed, "
        "petal_slab_utilization_pct, buffer_shield_hwm_pct, "
        "lob_throughput_m_ord_s, latency_p99_9_ns, lob_mode, shield_active, "
        "monotonic_ok, is_warmup, fnv1a_64, schema_id, pos_x, pos_y, pos_z, "
        "cross_track_cm, q3_edge_mask, payload_hex FROM telemetry_frames "
        "ORDER BY mono_ns) TO '" +
        p_sql + "' (FORMAT PARQUET, COMPRESSION ZSTD);";
    if (!session.exec(copy_sql, error)) {
      return false;
    }
  }

  return true;
}
#endif

void print_report(const CliOptions &opts, const ParsedDump &dump) {
  std::cout << "=== Octulip Flight Dump Report ===\n";
  std::cout << "File            : " << opts.input_path << " (" << dump.file_bytes
            << " bytes)\n";
  std::cout << "Header          : " << (dump.header_ok ? "OK" : "FAIL")
            << "\n";
  if (!dump.header_ok) {
    std::cout << "Header Error    : " << dump.header_error << "\n";
    return;
  }

  std::cout << "Version         : " << dump.header.version << "\n";
  std::cout << "Sample Size     : " << dump.header.sample_size << " bytes\n";
  std::cout << "Payload Bytes   : expected=" << dump.header.payload_bytes
            << " actual=" << dump.actual_payload_bytes << "\n";
  std::cout << "Total Records   : " << dump.complete_samples
            << " (header=" << dump.header.sample_count << ")\n";
  std::cout << "Valid / Bad     : " << dump.valid_records << " / "
            << dump.bad_records << "\n";
  if (dump.truncated) {
    std::cout << "Tail Status     : TRUNCATED/SIZE_MISMATCH"
              << " (trailing_partial_bytes=" << dump.trailing_partial_bytes
              << ")\n";
  } else {
    std::cout << "Tail Status     : OK\n";
  }
  std::cout << "FNV-1a64        : " << (dump.checksum_ok ? "OK" : "MISMATCH")
            << " (expected=" << format_hex64(dump.header.checksum_fnv1a64)
            << " computed=" << format_hex64(dump.computed_fnv1a64) << ")\n";
  if (dump.header.tsc_freq_hz > 0) {
    std::cout << "Time Scale      : calibrated (tsc_freq_hz="
              << dump.header.tsc_freq_hz << ")\n";
  } else {
    std::cout << "Time Scale      : raw_rdtscp (tsc_freq_hz=0)\n";
  }
  if (dump.header.dump_flags != 0) {
    std::cout << "Dump Flags      :";
    if ((dump.header.dump_flags & kFlightDumpFlagRingUnwrapped) != 0) {
      std::cout << " RING_UNWRAPPED";
    }
    if ((dump.header.dump_flags & kFlightDumpFlagFsynced) != 0) {
      std::cout << " FSYNCED";
    }
    if ((dump.header.dump_flags & kFlightDumpFlagGuardSlot) != 0) {
      std::cout << " GUARD_SLOT";
    }
    if ((dump.header.dump_flags & kFlightDumpFlagChunked) != 0) {
      std::cout << " CHUNKED";
    }
    std::cout << " (0x" << std::hex << dump.header.dump_flags << std::dec
              << ")\n";
  }
  if (dump.chunked) {
    std::cout << "Chunks          : " << dump.valid_chunks << "/"
              << dump.total_chunks << " valid (corrupt=" << dump.corrupt_chunks
              << ")\n";
  }

  if (!dump.samples.empty()) {
    std::cout << "Time Range      : mono_ns=[" << dump.min_mono_ns << ", "
              << dump.max_mono_ns << "]\n";
    const auto &c = dump.last_critical;
    const uint64_t crit_ns =
        sample_timestamp_ns(c.rdtscp, dump.header.tsc_freq_hz);
    std::cout << "Last Critical   : seq=" << c.sequence_id
              << " mono_ns=" << crit_ns << " epoch=" << c.epoch_id
              << " mission=" << c.mission_id << " ch=" << c.channel_id
              << " flags=" << sample_flags_label(c.flags) << "\n";
  } else {
    std::cout << "Time Range      : (empty)\n";
  }
}

[[nodiscard]] bool write_summary_json(const std::string &path,
                                      const CliOptions &opts,
                                      const ParsedDump &dump,
                                      std::string &error) {
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) {
    error = "Failed to open JSON output: " + path;
    return false;
  }

  const char *status = "OK";
  if (!dump.header_ok) {
    status = "BAD_HEADER";
  } else if (dump.truncated) {
    status = "TRUNCATED";
  } else if (!dump.checksum_ok) {
    status = "CHECKSUM_MISMATCH";
  }

  const std::size_t kMaxPreview = 256;
  const std::size_t start_idx =
      (dump.samples.size() > kMaxPreview) ? (dump.samples.size() - kMaxPreview)
                                          : 0;

  out << "{\n"
      << "  \"status\": \"" << status << "\",\n"
      << "  \"header_ok\": " << (dump.header_ok ? "true" : "false") << ",\n"
      << "  \"checksum_ok\": " << (dump.checksum_ok ? "true" : "false") << ",\n"
      << "  \"truncated\": " << (dump.truncated ? "true" : "false") << ",\n"
      << "  \"chunked\": " << (dump.chunked ? "true" : "false") << ",\n"
      << "  \"total_chunks\": " << dump.total_chunks << ",\n"
      << "  \"valid_chunks\": " << dump.valid_chunks << ",\n"
      << "  \"corrupt_chunks\": " << dump.corrupt_chunks << ",\n"
      << "  \"valid_records\": " << dump.valid_records << ",\n"
      << "  \"bad_records\": " << dump.bad_records << ",\n"
      << "  \"tsc_freq_hz\": " << dump.header.tsc_freq_hz << ",\n"
      << "  \"fnv1a64_hex\": \"" << format_hex64(dump.computed_fnv1a64)
      << "\",\n"
      << "  \"run_id\": \""
      << octulip::ext::flight::detail::json_escape(opts.run_id) << "\",\n"
      << "  \"samples\": [\n";

  for (std::size_t i = start_idx; i < dump.samples.size(); ++i) {
    const auto &s = dump.samples[i];
    const uint64_t t_ns = sample_timestamp_ns(s.rdtscp, dump.header.tsc_freq_hz);
    out << "    {\"seq\": " << s.sequence_id << ", \"t_ns\": " << t_ns
        << ", \"epoch\": " << s.epoch_id << ", \"mission\": " << s.mission_id
        << ", \"channel\": " << s.channel_id << ", \"flags\": " << s.flags
        << ", \"schema_id\": " << s.reserved;
    if (s.reserved == kPayloadSchemaFlightPose) {
      FlightPosePayload p{};
      std::memcpy(&p, s.payload, sizeof(p));
      out << ", \"pos_x\": " << finite_or_zero(p.pos_x)
          << ", \"pos_y\": " << finite_or_zero(p.pos_y)
          << ", \"pos_z\": " << finite_or_zero(p.pos_z)
          << ", \"latency_ns\": " << finite_or_zero(p.latency_ns)
          << ", \"cross_track_cm\": " << finite_or_zero(p.cross_track_cm)
          << ", \"q3_edge_mask\": " << p.q3_edge_mask
          << ", \"speed_mps\": " << finite_or_zero(p.speed_mps)
          << ", \"missed_deadlines\": " << p.missed_deadlines;
    } else if (s.reserved == kPayloadSchemaCoreMetrics) {
      CoreMetricsPayload m{};
      std::memcpy(&m, s.payload, sizeof(m));
      out << ", \"orders_processed\": " << m.orders_processed
          << ", \"buffer_shield_hwm_pct\": "
          << finite_or_zero(m.buffer_shield_hwm_pct)
          << ", \"latency_p99_9_ns\": " << finite_or_zero(m.latency_p99_9_ns);
    } else if (s.reserved == kPayloadSchemaFlightState) {
      FlightStatePayload fs{};
      std::memcpy(&fs, s.payload, sizeof(fs));
      out << ", \"drone_id\": " << fs.drone_id
          << ", \"cargo_state\": " << fs.cargo_state
          << ", \"checkpoint_id\": " << fs.checkpoint_id;
    }
    out << "}" << ((i + 1 < dump.samples.size()) ? "," : "") << "\n";
  }

  out << "  ]\n}\n";
  out.flush();
  if (!out) {
    error = "Failed while writing JSON output: " + path;
    return false;
  }
  return true;
}

} // namespace

int main(int argc, char **argv) {
  CliOptions opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    std::cerr << "Error: " << error << "\n";
    print_usage(argc > 0 ? argv[0] : "octulip_flight_dump_reader");
    return kExitIoOrUsage;
  }
  if (opts.show_help) {
    print_usage(argc > 0 ? argv[0] : "octulip_flight_dump_reader");
    return kExitOk;
  }

  std::vector<std::byte> bytes;
  if (!read_binary_file(opts.input_path, bytes, error)) {
    std::cerr << "Error: " << error << "\n";
    return kExitIoOrUsage;
  }

  const ParsedDump dump = inspect_dump(bytes);
  print_report(opts, dump);

  if (!opts.out_json.empty()) {
    if (!write_summary_json(opts.out_json, opts, dump, error)) {
      std::cerr << "Error: " << error << "\n";
      return kExitExportError;
    }
    std::cout << "Export JSON     : " << opts.out_json << "\n";
  }

  if (!dump.header_ok) {
    return kExitBadHeader;
  }

  if (!opts.out_mcap.empty()) {
    if (!octulip::ext::flight::export_flight_dump_mcap(
            opts.out_mcap, dump.samples, dump.header.tsc_freq_hz, opts.run_id,
            error)) {
      std::cerr << "Error: " << error << "\n";
      return kExitExportError;
    }
    std::cout << "Export MCAP     : " << opts.out_mcap << " ("
              << dump.samples.size() << " samples)\n";
  }

  if (!opts.out_pftrace.empty()) {
    if (!octulip::ext::flight::export_flight_dump_pftrace(
            opts.out_pftrace, dump.samples, dump.header.tsc_freq_hz,
            opts.run_id, error)) {
      std::cerr << "Error: " << error << "\n";
      return kExitExportError;
    }
    std::cout << "Export Pftrace  : " << opts.out_pftrace << " ("
              << dump.samples.size() << " samples)\n";
  }

  if (!opts.out_csv.empty()) {
    if (!write_csv_export(opts.out_csv, opts.run_id, dump, error)) {
      std::cerr << "Error: " << error << "\n";
      return kExitExportError;
    }
    std::cout << "Export CSV      : " << opts.out_csv << " ("
              << dump.samples.size() << " rows)\n";
  }

  if (!opts.out_duckdb.empty() || !opts.out_parquet.empty()) {
#if defined(OCTULIP_FLIGHT_READER_HAS_DUCKDB)
    if (!export_duckdb_and_parquet(opts, dump, error)) {
      std::cerr << "Error: " << error << "\n";
      return kExitExportError;
    }
    if (!opts.out_duckdb.empty()) {
      std::cout << "Export DuckDB   : " << opts.out_duckdb << " ("
                << dump.samples.size() << " rows)\n";
    }
    if (!opts.out_parquet.empty()) {
      std::cout << "Export Parquet  : " << opts.out_parquet << " (ZSTD, "
                << dump.samples.size() << " rows)\n";
    }
#else
    std::cerr << "Error: DuckDB support was not compiled into this binary; "
                 "--out-duckdb and --out-parquet are unavailable.\n";
    return kExitExportError;
#endif
  }

  if (dump.truncated) {
    return kExitTruncated;
  }
  if (!dump.checksum_ok) {
    return kExitChecksumMismatch;
  }
  return kExitOk;
}
