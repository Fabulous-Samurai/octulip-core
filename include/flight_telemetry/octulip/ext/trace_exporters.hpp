#pragma once

// ============================================================================
// include/flight_telemetry/octulip/ext/trace_exporters.hpp
// Octulip v2.6 — Zero-dependency MCAP v0 and Perfetto .pftrace exporters.
// Consumes recovered TelemetrySample records without modifying ABI-frozen PODs
// and without external protobuf/mcap/Node SDK dependencies.
// ============================================================================

#include "octulip/ext/telemetry_sample.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace octulip::ext::flight {

namespace detail {

[[nodiscard]] inline uint64_t exporter_timestamp_ns(uint64_t raw_rdtscp,
                                                    uint64_t tsc_freq_hz) noexcept {
  if (tsc_freq_hz == 0) {
    return raw_rdtscp;
  }
  const uint64_t sec = raw_rdtscp / tsc_freq_hz;
  const uint64_t rem = raw_rdtscp % tsc_freq_hz;
  return sec * 1000000000ULL + (rem * 1000000000ULL) / tsc_freq_hz;
}

[[nodiscard]] inline double exporter_finite(float v) noexcept {
  return std::isfinite(v) ? static_cast<double>(v) : 0.0;
}

[[nodiscard]] inline std::string json_escape(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 8);
  static constexpr char kHex[] = "0123456789abcdef";
  for (unsigned char ch : input) {
    switch (ch) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (ch < 0x20) {
        out += "\\u00";
        out.push_back(kHex[(ch >> 4) & 0x0Fu]);
        out.push_back(kHex[ch & 0x0Fu]);
      } else {
        out.push_back(static_cast<char>(ch));
      }
      break;
    }
  }
  return out;
}

[[nodiscard]] inline uint32_t crc32_update(uint32_t crc, const uint8_t *data,
                                           std::size_t len) noexcept {
  for (std::size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      const uint32_t mask = -(crc & 1u);
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return crc;
}

[[nodiscard]] inline uint32_t crc32_ieee(const uint8_t *data,
                                         std::size_t len) noexcept {
  return ~crc32_update(0xFFFFFFFFu, data, len);
}

inline void append_u8(std::vector<uint8_t> &buf, uint8_t v) {
  buf.push_back(v);
}

inline void append_le16(std::vector<uint8_t> &buf, uint16_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xFFu));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void append_le32(std::vector<uint8_t> &buf, uint32_t v) {
  for (int i = 0; i < 4; ++i) {
    buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
  }
}

inline void append_le64(std::vector<uint8_t> &buf, uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
  }
}

inline void append_bytes(std::vector<uint8_t> &buf, const void *data,
                         std::size_t len) {
  if (len == 0) {
    return;
  }
  const auto *p = static_cast<const uint8_t *>(data);
  buf.insert(buf.end(), p, p + len);
}

inline void append_mcap_string(std::vector<uint8_t> &buf, std::string_view s) {
  append_le32(buf, static_cast<uint32_t>(s.size()));
  append_bytes(buf, s.data(), s.size());
}

inline void append_mcap_record(std::vector<uint8_t> &buf, uint8_t opcode,
                               const std::vector<uint8_t> &body) {
  append_u8(buf, opcode);
  append_le64(buf, static_cast<uint64_t>(body.size()));
  append_bytes(buf, body.data(), body.size());
}

inline void append_mcap_schema(std::vector<uint8_t> &buf, uint16_t id,
                               std::string_view name,
                               std::string_view json_schema) {
  std::vector<uint8_t> body;
  append_le16(body, id);
  append_mcap_string(body, name);
  append_mcap_string(body, "jsonschema");
  append_mcap_string(body, json_schema);
  append_mcap_record(buf, 0x03, body);
}

inline void append_mcap_channel(std::vector<uint8_t> &buf, uint16_t id,
                                uint16_t schema_id, std::string_view topic) {
  std::vector<uint8_t> body;
  append_le16(body, id);
  append_le16(body, schema_id);
  append_mcap_string(body, topic);
  append_mcap_string(body, "json");
  append_le32(body, 0u); // empty metadata map
  append_mcap_record(buf, 0x04, body);
}

inline void append_mcap_message(std::vector<uint8_t> &buf, uint16_t channel_id,
                                uint32_t sequence, uint64_t t_ns,
                                std::string_view json_payload) {
  std::vector<uint8_t> body;
  body.reserve(22 + json_payload.size());
  append_le16(body, channel_id);
  append_le32(body, sequence);
  append_le64(body, t_ns); // log_time
  append_le64(body, t_ns); // publish_time
  append_bytes(body, json_payload.data(), json_payload.size());
  append_mcap_record(buf, 0x05, body);
}

struct Quat {
  double x{0.0};
  double y{0.0};
  double z{0.0};
  double w{1.0};
};

// Analytical roll/pitch/yaw quaternion from velocity & acceleration vectors.
[[nodiscard]] inline Quat quat_from_rpy(double roll, double pitch,
                                        double yaw) noexcept {
  const double cr = std::cos(roll * 0.5);
  const double sr = std::sin(roll * 0.5);
  const double cp = std::cos(pitch * 0.5);
  const double sp = std::sin(pitch * 0.5);
  const double cy = std::cos(yaw * 0.5);
  const double sy = std::sin(yaw * 0.5);
  Quat q{};
  q.w = cr * cp * cy + sr * sp * sy;
  q.x = sr * cp * cy - cr * sp * sy;
  q.y = cr * sp * cy + sr * cp * sy;
  q.z = cr * cp * sy - sr * sp * cy;
  const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (n > 1e-12 && std::isfinite(n)) {
    q.x /= n;
    q.y /= n;
    q.z /= n;
    q.w /= n;
  } else {
    q = Quat{};
  }
  return q;
}

inline void pb_varint(std::vector<uint8_t> &buf, uint64_t val) {
  while (val >= 0x80u) {
    buf.push_back(static_cast<uint8_t>((val & 0x7Fu) | 0x80u));
    val >>= 7;
  }
  buf.push_back(static_cast<uint8_t>(val));
}

inline void pb_tag(std::vector<uint8_t> &buf, uint32_t field,
                   uint32_t wire_type) {
  pb_varint(buf, (static_cast<uint64_t>(field) << 3) | wire_type);
}

inline void pb_uint64(std::vector<uint8_t> &buf, uint32_t field, uint64_t val) {
  pb_tag(buf, field, 0);
  pb_varint(buf, val);
}

inline void pb_uint32(std::vector<uint8_t> &buf, uint32_t field, uint32_t val) {
  pb_tag(buf, field, 0);
  pb_varint(buf, val);
}

inline void pb_double(std::vector<uint8_t> &buf, uint32_t field, double val) {
  pb_tag(buf, field, 1);
  uint64_t bits = 0;
  std::memcpy(&bits, &val, sizeof(bits));
  append_le64(buf, bits);
}

inline void pb_string(std::vector<uint8_t> &buf, uint32_t field,
                      std::string_view s) {
  pb_tag(buf, field, 2);
  pb_varint(buf, s.size());
  append_bytes(buf, s.data(), s.size());
}

inline void pb_submsg(std::vector<uint8_t> &buf, uint32_t field,
                      const std::vector<uint8_t> &inner) {
  pb_tag(buf, field, 2);
  pb_varint(buf, inner.size());
  append_bytes(buf, inner.data(), inner.size());
}

inline void pf_emit_track_descriptor(std::vector<uint8_t> &trace, uint64_t uuid,
                                     std::string_view name,
                                     uint64_t parent_uuid, bool is_counter,
                                     uint32_t counter_unit = 0u) {
  std::vector<uint8_t> td;
  pb_uint64(td, 1, uuid);
  pb_string(td, 2, name);
  if (parent_uuid != 0) {
    pb_uint64(td, 5, parent_uuid);
  }
  if (is_counter) {
    std::vector<uint8_t> cd;
    if (counter_unit != 0u) {
      pb_uint32(cd, 3, counter_unit);
    }
    pb_submsg(td, 8, cd);
  }
  std::vector<uint8_t> pkt;
  pb_uint32(pkt, 10, 1u); // trusted_packet_sequence_id
  pb_submsg(pkt, 60, td); // track_descriptor
  pb_submsg(trace, 1, pkt);
}

inline void pf_emit_track_event(std::vector<uint8_t> &trace, uint64_t ts_ns,
                                uint32_t type, uint64_t track_uuid,
                                std::string_view name,
                                bool has_double_counter = false,
                                double double_val = 0.0) {
  std::vector<uint8_t> ev;
  pb_uint32(ev, 9, type);
  pb_uint64(ev, 11, track_uuid);
  if (!name.empty()) {
    pb_string(ev, 23, name);
  }
  if (has_double_counter) {
    pb_double(ev, 44, double_val);
  }
  std::vector<uint8_t> pkt;
  pb_uint64(pkt, 8, ts_ns); // timestamp
  pb_uint32(pkt, 10, 1u);   // trusted_packet_sequence_id
  pb_submsg(pkt, 11, ev);   // track_event
  pb_submsg(trace, 1, pkt);
}

} // namespace detail

// Uncompressed MCAP v0 exporter with IEEE CRC32 integrity on Chunk and DataEnd.
[[nodiscard]] inline bool export_flight_dump_mcap(
    const std::string &path, const std::vector<TelemetrySample> &samples,
    uint64_t tsc_freq_hz, const std::string &run_id, std::string &err_out) {
  if (tsc_freq_hz == 0) {
    std::cerr << "Warning: tsc_freq_hz == 0; exporting MCAP with raw rdtscp "
                 "timestamp units.\n";
  }

  static constexpr std::array<uint8_t, 8> kMcapMagic = {
      0x89, 0x4D, 0x43, 0x41, 0x50, 0x30, 0x0D, 0x0A};

  std::vector<uint8_t> out;
  out.reserve(4096 + samples.size() * 256);
  detail::append_bytes(out, kMcapMagic.data(), kMcapMagic.size());

  // Header record (0x01)
  {
    std::vector<uint8_t> hdr;
    detail::append_mcap_string(hdr, "octulip_flight_v1");
    detail::append_mcap_string(hdr, "octulip-trace-exporters/2.6");
    detail::append_mcap_record(out, 0x01, hdr);
  }

  // 5 Schemas (jsonschema) and 5 Channels (json)
  detail::append_mcap_schema(
      out, 1, "octulip.FlightPosePayload",
      R"({"type":"object","properties":{"seq":{"type":"integer"},"t_ns":{"type":"integer"},"pos_x":{"type":"number"},"pos_y":{"type":"number"},"pos_z":{"type":"number"},"latency_ns":{"type":"number"},"cross_track_cm":{"type":"number"},"q3_edge_mask":{"type":"integer"},"speed_mps":{"type":"number"},"missed_deadlines":{"type":"integer"}}})");
  detail::append_mcap_schema(
      out, 2, "octulip.CoreMetricsPayload",
      R"({"type":"object","properties":{"seq":{"type":"integer"},"t_ns":{"type":"integer"},"orders_processed":{"type":"integer"},"petal_slab_utilization_pct":{"type":"number"},"buffer_shield_hwm_pct":{"type":"number"},"lob_throughput_m_ord_s":{"type":"number"},"latency_p99_9_ns":{"type":"number"},"lob_mode":{"type":"integer"},"flags_extra":{"type":"integer"}}})");
  detail::append_mcap_schema(
      out, 3, "octulip.FlightStatePayload",
      R"({"type":"object","properties":{"seq":{"type":"integer"},"t_ns":{"type":"integer"},"drone_id":{"type":"integer"},"cargo_state":{"type":"integer"},"checkpoint_id":{"type":"integer"},"alt_m":{"type":"number"},"err_cm":{"type":"number"}}})");
  detail::append_mcap_schema(
      out, 4, "octulip.FlightEvent",
      R"({"type":"object","properties":{"seq":{"type":"integer"},"t_ns":{"type":"integer"},"event":{"type":"string"},"flags":{"type":"integer"},"run_id":{"type":"string"},"missed_deadlines":{"type":"integer"}}})");
  detail::append_mcap_schema(
      out, 5, "foxglove.PosesInFrame",
      R"({"type":"object","properties":{"timestamp":{"type":"object","properties":{"sec":{"type":"integer"},"nsec":{"type":"integer"}}},"frame_id":{"type":"string"},"poses":{"type":"array","items":{"type":"object"}}}})");

  detail::append_mcap_channel(out, 1, 1, "/octulip/pose");
  detail::append_mcap_channel(out, 2, 2, "/octulip/metrics");
  detail::append_mcap_channel(out, 3, 3, "/octulip/state");
  detail::append_mcap_channel(out, 4, 4, "/octulip/events");
  detail::append_mcap_channel(out, 5, 5, "/octulip/foxglove_pose");

  // Build uncompressed Chunk records buffer.
  std::vector<uint8_t> chunk_records;
  chunk_records.reserve(samples.size() * 256);

  uint64_t msg_start = 0;
  uint64_t msg_end = 0;
  bool have_msg = false;
  uint32_t seq_pose = 0, seq_metrics = 0, seq_state = 0, seq_event = 0,
           seq_fg = 0;

  bool have_prev_pose = false;
  uint64_t prev_t_ns = 0;
  double prev_x = 0.0, prev_y = 0.0, prev_z = 0.0;
  double prev_vx = 0.0, prev_vy = 0.0, prev_vz = 0.0;
  uint32_t prev_missed_deadlines = 0u;

  const std::string esc_run = detail::json_escape(run_id);

  auto track_time = [&](uint64_t t_ns) {
    if (!have_msg) {
      msg_start = t_ns;
      msg_end = t_ns;
      have_msg = true;
    } else {
      msg_start = std::min(msg_start, t_ns);
      msg_end = std::max(msg_end, t_ns);
    }
  };

  auto emit_event = [&](uint64_t t_ns, const TelemetrySample &s,
                        std::string_view event_name, uint32_t missed) {
    std::ostringstream oss;
    oss << "{\"seq\":" << s.sequence_id << ",\"t_ns\":" << t_ns
        << ",\"event\":\"" << event_name << "\",\"flags\":" << s.flags
        << ",\"run_id\":\"" << esc_run << "\",\"missed_deadlines\":" << missed
        << "}";
    detail::append_mcap_message(chunk_records, 4, seq_event++, t_ns, oss.str());
    track_time(t_ns);
  };

  for (const auto &s : samples) {
    const uint64_t t_ns = detail::exporter_timestamp_ns(s.rdtscp, tsc_freq_hz);
    uint32_t missed_now = prev_missed_deadlines;

    if (s.reserved == kPayloadSchemaFlightPose) {
      FlightPosePayload p{};
      std::memcpy(&p, s.payload, sizeof(p));
      const double px = detail::exporter_finite(p.pos_x);
      const double py = detail::exporter_finite(p.pos_y);
      const double pz = detail::exporter_finite(p.pos_z);
      const double lat = detail::exporter_finite(p.latency_ns);
      const double err = detail::exporter_finite(p.cross_track_cm);
      const double spd = detail::exporter_finite(p.speed_mps);
      missed_now = p.missed_deadlines;

      {
        std::ostringstream oss;
        oss << std::setprecision(9) << "{\"seq\":" << s.sequence_id
            << ",\"t_ns\":" << t_ns << ",\"epoch\":" << s.epoch_id
            << ",\"mission\":" << s.mission_id << ",\"channel\":" << s.channel_id
            << ",\"pos_x\":" << px << ",\"pos_y\":" << py << ",\"pos_z\":" << pz
            << ",\"latency_ns\":" << lat << ",\"cross_track_cm\":" << err
            << ",\"q3_edge_mask\":" << p.q3_edge_mask
            << ",\"speed_mps\":" << spd
            << ",\"missed_deadlines\":" << p.missed_deadlines << "}";
        detail::append_mcap_message(chunk_records, 1, seq_pose++, t_ns,
                                    oss.str());
        track_time(t_ns);
      }

      // Derive analytical RPY quaternion from velocity/acceleration.
      double vx = prev_vx, vy = prev_vy, vz = prev_vz;
      double ax = 0.0, ay = 0.0;
      if (have_prev_pose && t_ns > prev_t_ns) {
        const double dt = static_cast<double>(t_ns - prev_t_ns) * 1e-9;
        if (dt > 1e-9) {
          vx = (px - prev_x) / dt;
          vy = (py - prev_y) / dt;
          vz = (pz - prev_z) / dt;
          ax = (vx - prev_vx) / dt;
          ay = (vy - prev_vy) / dt;
        }
      }
      const double yaw = (std::fabs(vx) + std::fabs(vy) > 1e-6)
                             ? std::atan2(vy, vx)
                             : 0.0;
      const double pitch =
          std::clamp(std::atan2(-vz, std::hypot(vx, vy) + 1e-6) -
                         std::clamp(ax * 0.02, -0.35, 0.35),
                     -0.75, 0.75);
      const double roll = std::clamp(ay * 0.02, -0.75, 0.75);
      const detail::Quat q = detail::quat_from_rpy(roll, pitch, yaw);

      {
        const uint64_t sec = t_ns / 1000000000ULL;
        const uint64_t nsec = t_ns % 1000000000ULL;
        std::ostringstream oss;
        oss << std::setprecision(9) << "{\"timestamp\":{\"sec\":" << sec
            << ",\"nsec\":" << nsec
            << "},\"frame_id\":\"map\",\"poses\":[{\"position\":{\"x\":" << px
            << ",\"y\":" << py << ",\"z\":" << pz
            << "},\"orientation\":{\"x\":" << q.x << ",\"y\":" << q.y
            << ",\"z\":" << q.z << ",\"w\":" << q.w << "}}]}";
        detail::append_mcap_message(chunk_records, 5, seq_fg++, t_ns,
                                    oss.str());
        track_time(t_ns);
      }

      if (have_prev_pose && p.missed_deadlines > prev_missed_deadlines) {
        emit_event(t_ns, s, "DeadlineMiss", p.missed_deadlines);
      }
      have_prev_pose = true;
      prev_t_ns = t_ns;
      prev_x = px;
      prev_y = py;
      prev_z = pz;
      prev_vx = vx;
      prev_vy = vy;
      prev_vz = vz;
      prev_missed_deadlines = p.missed_deadlines;
    } else if (s.reserved == kPayloadSchemaCoreMetrics) {
      CoreMetricsPayload m{};
      std::memcpy(&m, s.payload, sizeof(m));
      std::ostringstream oss;
      oss << std::setprecision(9) << "{\"seq\":" << s.sequence_id
          << ",\"t_ns\":" << t_ns << ",\"epoch\":" << s.epoch_id
          << ",\"mission\":" << s.mission_id << ",\"channel\":" << s.channel_id
          << ",\"orders_processed\":" << m.orders_processed
          << ",\"petal_slab_utilization_pct\":"
          << detail::exporter_finite(m.petal_slab_utilization_pct)
          << ",\"buffer_shield_hwm_pct\":"
          << detail::exporter_finite(m.buffer_shield_hwm_pct)
          << ",\"lob_throughput_m_ord_s\":"
          << detail::exporter_finite(m.lob_throughput_m_ord_s)
          << ",\"latency_p99_9_ns\":"
          << detail::exporter_finite(m.latency_p99_9_ns)
          << ",\"lob_mode\":" << m.lob_mode
          << ",\"flags_extra\":" << m.flags_extra << "}";
      detail::append_mcap_message(chunk_records, 2, seq_metrics++, t_ns,
                                  oss.str());
      track_time(t_ns);
    } else if (s.reserved == kPayloadSchemaFlightState) {
      FlightStatePayload fs{};
      std::memcpy(&fs, s.payload, sizeof(fs));
      std::ostringstream oss;
      oss << std::setprecision(9) << "{\"seq\":" << s.sequence_id
          << ",\"t_ns\":" << t_ns << ",\"epoch\":" << s.epoch_id
          << ",\"mission\":" << s.mission_id << ",\"channel\":" << s.channel_id
          << ",\"drone_id\":" << fs.drone_id
          << ",\"cargo_state\":" << fs.cargo_state
          << ",\"checkpoint_id\":" << fs.checkpoint_id
          << ",\"alt_m\":" << detail::exporter_finite(fs.alt_m)
          << ",\"err_cm\":" << detail::exporter_finite(fs.err_cm) << "}";
      detail::append_mcap_message(chunk_records, 3, seq_state++, t_ns,
                                  oss.str());
      track_time(t_ns);
    }

    if ((s.flags & static_cast<uint16_t>(SampleFlags::ShieldActive)) != 0) {
      emit_event(t_ns, s, "ShieldActive", missed_now);
    }
    if ((s.flags & static_cast<uint16_t>(SampleFlags::CrashMarker)) != 0) {
      emit_event(t_ns, s, "CrashMarker", missed_now);
    }
  }

  // Chunk record (0x06) with IEEE CRC32 over uncompressed records.
  {
    const uint32_t chunk_crc =
        detail::crc32_ieee(chunk_records.data(), chunk_records.size());
    std::vector<uint8_t> chunk;
    chunk.reserve(44 + chunk_records.size());
    detail::append_le64(chunk, msg_start);
    detail::append_le64(chunk, msg_end);
    detail::append_le64(chunk, static_cast<uint64_t>(chunk_records.size()));
    detail::append_le32(chunk, chunk_crc);
    detail::append_mcap_string(chunk, ""); // uncompressed
    detail::append_le64(chunk, static_cast<uint64_t>(chunk_records.size()));
    detail::append_bytes(chunk, chunk_records.data(), chunk_records.size());
    detail::append_mcap_record(out, 0x06, chunk);
  }

  // DataEnd record (0x0F) with IEEE CRC32 over bytes after leading magic.
  {
    const uint32_t data_crc =
        detail::crc32_ieee(out.data() + kMcapMagic.size(),
                           out.size() - kMcapMagic.size());
    std::vector<uint8_t> de;
    detail::append_le32(de, data_crc);
    detail::append_mcap_record(out, 0x0F, de);
  }

  // Footer record (0x02): no summary section.
  {
    std::vector<uint8_t> footer;
    detail::append_le64(footer, 0u);
    detail::append_le64(footer, 0u);
    detail::append_le32(footer, 0u);
    detail::append_mcap_record(out, 0x02, footer);
  }

  detail::append_bytes(out, kMcapMagic.data(), kMcapMagic.size());

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    err_out = "Failed to open MCAP output: " + path;
    return false;
  }
  file.write(reinterpret_cast<const char *>(out.data()),
             static_cast<std::streamsize>(out.size()));
  file.flush();
  if (!file) {
    err_out = "Failed while writing MCAP output: " + path;
    return false;
  }
  return true;
}

// Zero-dependency Perfetto .pftrace minimal protobuf wire-format exporter.
[[nodiscard]] inline bool export_flight_dump_pftrace(
    const std::string &path, const std::vector<TelemetrySample> &samples,
    uint64_t tsc_freq_hz, const std::string & /*run_id*/, std::string &err_out) {
  if (tsc_freq_hz == 0) {
    std::cerr << "Warning: tsc_freq_hz == 0; exporting Perfetto trace with "
                 "raw rdtscp timestamp units.\n";
  }

  constexpr uint64_t kTrackHotControlLoop = 100u;
  constexpr uint64_t kTrackColdTelemetry = 200u;
  constexpr uint64_t kTrackLatencyNs = 201u;
  constexpr uint64_t kTrackCrossTrackCm = 202u;
  constexpr uint64_t kTrackShieldHwmPct = 203u;

  constexpr uint32_t kTypeSliceBegin = 1u;
  constexpr uint32_t kTypeSliceEnd = 2u;
  constexpr uint32_t kTypeInstant = 3u;
  constexpr uint32_t kTypeCounter = 4u;

  constexpr uint32_t kUnitTimeNs = 1u;
  constexpr uint32_t kUnitCount = 2u;

  std::vector<uint8_t> trace;
  trace.reserve(1024 + samples.size() * 128);

  detail::pf_emit_track_descriptor(trace, kTrackHotControlLoop,
                                   "HotPlane::ControlLoop", 0u, false);
  detail::pf_emit_track_descriptor(trace, kTrackColdTelemetry,
                                   "ColdPlane::Telemetry", 0u, false);
  detail::pf_emit_track_descriptor(trace, kTrackLatencyNs, "latency_ns",
                                   kTrackColdTelemetry, true, kUnitTimeNs);
  detail::pf_emit_track_descriptor(trace, kTrackCrossTrackCm, "cross_track_cm",
                                   kTrackColdTelemetry, true, kUnitCount);
  detail::pf_emit_track_descriptor(trace, kTrackShieldHwmPct,
                                   "buffer_shield_hwm_pct", kTrackColdTelemetry,
                                   true, kUnitCount);

  bool have_prev_pose = false;
  uint32_t prev_missed_deadlines = 0u;

  for (const auto &s : samples) {
    const uint64_t t_ns = detail::exporter_timestamp_ns(s.rdtscp, tsc_freq_hz);

    if (s.reserved == kPayloadSchemaFlightPose) {
      FlightPosePayload p{};
      std::memcpy(&p, s.payload, sizeof(p));
      const double lat_d = std::max(0.0, detail::exporter_finite(p.latency_ns));
      const uint64_t start_ns = (lat_d >= static_cast<double>(t_ns))
                                    ? 0ULL
                                    : (t_ns - static_cast<uint64_t>(lat_d));

      detail::pf_emit_track_event(trace, start_ns, kTypeSliceBegin,
                                  kTrackHotControlLoop, "ControlLoopStep");
      detail::pf_emit_track_event(trace, t_ns, kTypeSliceEnd,
                                  kTrackHotControlLoop, "");
      detail::pf_emit_track_event(trace, t_ns, kTypeCounter, kTrackLatencyNs,
                                  "", true, lat_d);
      detail::pf_emit_track_event(trace, t_ns, kTypeCounter, kTrackCrossTrackCm,
                                  "", true,
                                  detail::exporter_finite(p.cross_track_cm));

      if (have_prev_pose && p.missed_deadlines > prev_missed_deadlines) {
        detail::pf_emit_track_event(trace, t_ns, kTypeInstant,
                                    kTrackHotControlLoop, "DeadlineMiss");
      }
      have_prev_pose = true;
      prev_missed_deadlines = p.missed_deadlines;
    } else if (s.reserved == kPayloadSchemaCoreMetrics) {
      CoreMetricsPayload m{};
      std::memcpy(&m, s.payload, sizeof(m));
      detail::pf_emit_track_event(
          trace, t_ns, kTypeCounter, kTrackShieldHwmPct, "", true,
          detail::exporter_finite(m.buffer_shield_hwm_pct));
    }

    if ((s.flags & static_cast<uint16_t>(SampleFlags::ShieldActive)) != 0) {
      detail::pf_emit_track_event(trace, t_ns, kTypeInstant,
                                  kTrackHotControlLoop, "ShieldActive");
    }
    if ((s.flags & static_cast<uint16_t>(SampleFlags::CrashMarker)) != 0) {
      detail::pf_emit_track_event(trace, t_ns, kTypeInstant,
                                  kTrackHotControlLoop, "CrashMarker");
    }
  }

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    err_out = "Failed to open Perfetto trace output: " + path;
    return false;
  }
  file.write(reinterpret_cast<const char *>(trace.data()),
             static_cast<std::streamsize>(trace.size()));
  file.flush();
  if (!file) {
    err_out = "Failed while writing Perfetto trace output: " + path;
    return false;
  }
  return true;
}

} // namespace octulip::ext::flight
