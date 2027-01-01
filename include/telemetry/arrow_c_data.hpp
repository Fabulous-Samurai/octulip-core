#pragma once

// ============================================================================
// include/telemetry/arrow_c_data.hpp
//
// Zero-dependency Apache Arrow C Data Interface (ARROW_C_DATA_INTERFACE) ABI
// definitions, RAII lifetime wrappers, and SoA columnar exporters for frozen
// Octulip telemetry POD contracts:
//   1. Storage TelemetrySample (64B, 11 cols — ram_perf_telemetry)
//   2. OctulipTelemetrySnapshot (56B C-ABI, 8 cols)
//   3. Flight TelemetrySample + FlightPosePayload (64B, 11 cols)
//
// 100% ABI-compatible with DuckDB >= 1.5.6, nanoarrow, Apache Arrow, Polars,
// and PyArrow without external SDK dependencies.
// ============================================================================

#include "octulip_telemetry_abi.h"
#include "../flight_telemetry/octulip/ext/telemetry_sample.hpp"

#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <vector>

#ifndef ARROW_C_DATA_INTERFACE
#define ARROW_C_DATA_INTERFACE

extern "C" {

enum : int64_t {
  ARROW_FLAG_DICTIONARY_ORDERED = 1,
  ARROW_FLAG_NULLABLE = 2,
  ARROW_FLAG_MAP_KEYS_SORTED = 4,
};

struct ArrowSchema {
  // Array type description
  const char *format;
  const char *name;
  const char *metadata;
  int64_t flags;
  int64_t n_children;
  struct ArrowSchema **children;
  struct ArrowSchema *dictionary;

  // Release callback
  void (*release)(struct ArrowSchema *);
  // Opaque producer-specific data
  void *private_data;
};

struct ArrowArray {
  // Array data description
  int64_t length;
  int64_t null_count;
  int64_t offset;
  int64_t n_buffers;
  int64_t n_children;
  const void **buffers;
  struct ArrowArray **children;
  struct ArrowArray *dictionary;

  // Release callback
  void (*release)(struct ArrowArray *);
  // Opaque producer-specific data
  void *private_data;
};

} // extern "C"

#endif // ARROW_C_DATA_INTERFACE

static_assert(std::is_standard_layout_v<ArrowSchema>,
              "ArrowSchema must remain standard-layout for C ABI compatibility");
static_assert(std::is_standard_layout_v<ArrowArray>,
              "ArrowArray must remain standard-layout for C ABI compatibility");

namespace octulip::telemetry::arrow {

struct ColumnSpec {
  const char *name;
  const char *format;
};

namespace detail {

inline void noop_schema_release(ArrowSchema *schema) noexcept {
  if (schema) {
    schema->release = nullptr;
  }
}

inline void noop_array_release(ArrowArray *array) noexcept {
  if (array) {
    array->release = nullptr;
  }
}

template <std::size_t N> struct StructSchemaStorage {
  std::array<ArrowSchema, N> children{};
  std::array<ArrowSchema *, N> child_ptrs{};
};

template <std::size_t N> void release_struct_schema(ArrowSchema *schema) noexcept {
  if (!schema || !schema->release) {
    return;
  }
  const std::unique_ptr<StructSchemaStorage<N>> owned(
      static_cast<StructSchemaStorage<N> *>(schema->private_data));
  if (owned) {
    for (std::size_t i = 0; i < N; ++i) {
      if (owned->children[i].release) {
        owned->children[i].release(&owned->children[i]);
      }
    }
  }
  schema->children = nullptr;
  schema->n_children = 0;
  schema->private_data = nullptr;
  schema->release = nullptr;
}

template <std::size_t N>
[[nodiscard]] bool build_struct_schema(const std::array<ColumnSpec, N> &specs,
                                       ArrowSchema *out) noexcept {
  if (!out) {
    return false;
  }
  *out = ArrowSchema{};
  try {
    auto storage = std::make_unique<StructSchemaStorage<N>>();
    for (std::size_t i = 0; i < N; ++i) {
      ArrowSchema &child = storage->children[i];
      child.format = specs[i].format;
      child.name = specs[i].name;
      child.metadata = nullptr;
      child.flags = 0; // non-nullable
      child.n_children = 0;
      child.children = nullptr;
      child.dictionary = nullptr;
      child.release = &noop_schema_release;
      child.private_data = nullptr;
      storage->child_ptrs[i] = &child;
    }
    out->format = "+s";
    out->name = "";
    out->metadata = nullptr;
    out->flags = 0;
    out->n_children = static_cast<int64_t>(N);
    out->children = storage->child_ptrs.data();
    out->dictionary = nullptr;
    out->release = &release_struct_schema<N>;
    out->private_data = storage.release();
    return true;
  } catch (...) {
    *out = ArrowSchema{};
    return false;
  }
}

template <typename ColumnsStorage> struct StructArrayStorage {
  static constexpr std::size_t kCols = ColumnsStorage::kCols;
  ColumnsStorage columns{};
  std::array<const void *, 1> root_buffers{nullptr};
  std::array<std::array<const void *, 2>, kCols> child_buffers{};
  std::array<ArrowArray, kCols> children{};
  std::array<ArrowArray *, kCols> child_ptrs{};
};

template <typename ColumnsStorage>
void release_struct_array(ArrowArray *array) noexcept {
  if (!array || !array->release) {
    return;
  }
  const std::unique_ptr<StructArrayStorage<ColumnsStorage>> owned(
      static_cast<StructArrayStorage<ColumnsStorage> *>(array->private_data));
  if (owned) {
    for (std::size_t i = 0; i < ColumnsStorage::kCols; ++i) {
      if (owned->children[i].release) {
        owned->children[i].release(&owned->children[i]);
      }
    }
  }
  array->buffers = nullptr;
  array->children = nullptr;
  array->n_buffers = 0;
  array->n_children = 0;
  array->private_data = nullptr;
  array->release = nullptr;
}

template <typename ColumnsStorage, typename Elem>
void init_primitive_child(StructArrayStorage<ColumnsStorage> &storage,
                          std::size_t idx, int64_t length,
                          const Elem *data_ptr) noexcept {
  storage.child_buffers[idx][0] = nullptr; // non-nullable validity bitmap
  storage.child_buffers[idx][1] = static_cast<const void *>(data_ptr);
  ArrowArray &child = storage.children[idx];
  child.length = length;
  child.null_count = 0;
  child.offset = 0;
  child.n_buffers = 2;
  child.n_children = 0;
  child.buffers = storage.child_buffers[idx].data();
  child.children = nullptr;
  child.dictionary = nullptr;
  child.release = &noop_array_release;
  child.private_data = nullptr;
  storage.child_ptrs[idx] = &child;
}

template <typename ColumnsStorage>
void finalize_struct_array(StructArrayStorage<ColumnsStorage> *storage,
                           int64_t length, ArrowArray *out) noexcept {
  storage->root_buffers[0] = nullptr;
  out->length = length;
  out->null_count = 0;
  out->offset = 0;
  out->n_buffers = 1;
  out->n_children = static_cast<int64_t>(ColumnsStorage::kCols);
  out->buffers = storage->root_buffers.data();
  out->children = storage->child_ptrs.data();
  out->dictionary = nullptr;
  out->release = &release_struct_array<ColumnsStorage>;
  out->private_data = storage;
}

struct RamPerfColumns {
  static constexpr std::size_t kCols = 11;
  std::vector<uint64_t> ts_ns;
  std::vector<uint64_t> tasks_executed;
  std::vector<uint64_t> tasks_stolen;
  std::vector<uint64_t> failed_steals;
  std::vector<uint64_t> ram_active_bytes;
  std::vector<uint64_t> ram_capacity_bytes;
  std::vector<uint16_t> alloc_misses;
  std::vector<uint16_t> sentinel_isolations;
  std::vector<int32_t> bandit_arm;
  std::vector<float> p99_latency_us;
  std::vector<float> bandit_reward;

  void resize(std::size_t n) {
    ts_ns.resize(n);
    tasks_executed.resize(n);
    tasks_stolen.resize(n);
    failed_steals.resize(n);
    ram_active_bytes.resize(n);
    ram_capacity_bytes.resize(n);
    alloc_misses.resize(n);
    sentinel_isolations.resize(n);
    bandit_arm.resize(n);
    p99_latency_us.resize(n);
    bandit_reward.resize(n);
  }
};

struct SnapshotColumns {
  static constexpr std::size_t kCols = 8;
  std::vector<uint64_t> epoch_id;
  std::vector<uint64_t> orders_processed;
  std::vector<double> petal_slab_utilization_pct;
  std::vector<double> buffer_shield_hwm_pct;
  std::vector<double> lob_throughput_m_ord_s;
  std::vector<double> latency_p99_9_ns;
  std::vector<uint32_t> lob_mode;
  std::vector<uint32_t> shield_active;

  void resize(std::size_t n) {
    epoch_id.resize(n);
    orders_processed.resize(n);
    petal_slab_utilization_pct.resize(n);
    buffer_shield_hwm_pct.resize(n);
    lob_throughput_m_ord_s.resize(n);
    latency_p99_9_ns.resize(n);
    lob_mode.resize(n);
    shield_active.resize(n);
  }
};

struct FlightPoseColumns {
  static constexpr std::size_t kCols = 11;
  std::vector<uint64_t> rdtscp;
  std::vector<uint64_t> sequence_id;
  std::vector<uint32_t> epoch_id;
  std::vector<uint32_t> mission_id;
  std::vector<uint16_t> flags;
  std::vector<float> pos_x;
  std::vector<float> pos_y;
  std::vector<float> pos_z;
  std::vector<float> latency_ns;
  std::vector<float> cross_track_cm;
  std::vector<uint32_t> missed_deadlines;

  void resize(std::size_t n) {
    rdtscp.resize(n);
    sequence_id.resize(n);
    epoch_id.resize(n);
    mission_id.resize(n);
    flags.resize(n);
    pos_x.resize(n);
    pos_y.resize(n);
    pos_z.resize(n);
    latency_ns.resize(n);
    cross_track_cm.resize(n);
    missed_deadlines.resize(n);
  }
};

} // namespace detail

// ---------------------------------------------------------------------------
// Move-only RAII wrappers for ArrowSchema & ArrowArray
// ---------------------------------------------------------------------------
class ScopedArrowSchema {
public:
  ScopedArrowSchema() noexcept = default;
  ~ScopedArrowSchema() noexcept { reset(); }

  ScopedArrowSchema(const ScopedArrowSchema &) = delete;
  ScopedArrowSchema &operator=(const ScopedArrowSchema &) = delete;

  ScopedArrowSchema(ScopedArrowSchema &&other) noexcept : schema_(other.schema_) {
    other.schema_ = ArrowSchema{};
  }
  ScopedArrowSchema &operator=(ScopedArrowSchema &&other) noexcept {
    if (this != &other) {
      reset();
      schema_ = other.schema_;
      other.schema_ = ArrowSchema{};
    }
    return *this;
  }

  void reset() noexcept {
    if (schema_.release) {
      schema_.release(&schema_);
    }
    schema_ = ArrowSchema{};
  }

  [[nodiscard]] ArrowSchema *raw() noexcept { return &schema_; }
  [[nodiscard]] const ArrowSchema *raw() const noexcept { return &schema_; }
  [[nodiscard]] bool valid() const noexcept { return schema_.release != nullptr; }

  [[nodiscard]] ArrowSchema release_ownership() noexcept {
    ArrowSchema copy = schema_;
    schema_ = ArrowSchema{};
    return copy;
  }

private:
  ArrowSchema schema_{};
};

class ScopedArrowArray {
public:
  ScopedArrowArray() noexcept = default;
  ~ScopedArrowArray() noexcept { reset(); }

  ScopedArrowArray(const ScopedArrowArray &) = delete;
  ScopedArrowArray &operator=(const ScopedArrowArray &) = delete;

  ScopedArrowArray(ScopedArrowArray &&other) noexcept : array_(other.array_) {
    other.array_ = ArrowArray{};
  }
  ScopedArrowArray &operator=(ScopedArrowArray &&other) noexcept {
    if (this != &other) {
      reset();
      array_ = other.array_;
      other.array_ = ArrowArray{};
    }
    return *this;
  }

  void reset() noexcept {
    if (array_.release) {
      array_.release(&array_);
    }
    array_ = ArrowArray{};
  }

  [[nodiscard]] ArrowArray *raw() noexcept { return &array_; }
  [[nodiscard]] const ArrowArray *raw() const noexcept { return &array_; }
  [[nodiscard]] bool valid() const noexcept { return array_.release != nullptr; }

  [[nodiscard]] ArrowArray release_ownership() noexcept {
    ArrowArray copy = array_;
    array_ = ArrowArray{};
    return copy;
  }

private:
  ArrowArray array_{};
};

// ---------------------------------------------------------------------------
// 1. Storage TelemetrySample (64B, 11 cols matching ram_perf_telemetry)
//    Templated with concept to avoid circular include with storage bridge.
// ---------------------------------------------------------------------------
template <typename T>
concept StorageTelemetrySampleLike = requires(const T &s) {
  { s.timestamp_ns } -> std::convertible_to<uint64_t>;
  { s.tasks_executed } -> std::convertible_to<uint64_t>;
  { s.tasks_stolen } -> std::convertible_to<uint64_t>;
  { s.failed_steals } -> std::convertible_to<uint64_t>;
  { s.supervisor_active_bytes } -> std::convertible_to<uint64_t>;
  { s.supervisor_capacity_bytes } -> std::convertible_to<uint64_t>;
  { s.alloc_misses } -> std::convertible_to<uint16_t>;
  { s.sentinel_isolations } -> std::convertible_to<uint16_t>;
  { s.bandit_arm } -> std::convertible_to<int32_t>;
  { s.p99_latency_us } -> std::convertible_to<float>;
  { s.bandit_reward } -> std::convertible_to<float>;
};

inline constexpr std::array<ColumnSpec, 11> kRamPerfSchemaSpecs = {{
    {"ts_ns", "L"},
    {"tasks_executed", "L"},
    {"tasks_stolen", "L"},
    {"failed_steals", "L"},
    {"ram_active_bytes", "L"},
    {"ram_capacity_bytes", "L"},
    {"alloc_misses", "S"},
    {"sentinel_isolations", "S"},
    {"bandit_arm", "i"},
    {"p99_latency_us", "f"},
    {"bandit_reward", "f"},
}};

[[nodiscard]] inline bool export_storage_samples_schema(ArrowSchema *out) noexcept {
  return detail::build_struct_schema(kRamPerfSchemaSpecs, out);
}

template <StorageTelemetrySampleLike Sample>
[[nodiscard]] bool export_storage_samples_array(std::span<const Sample> samples,
                                                ArrowArray *out) noexcept {
  if (!out) {
    return false;
  }
  *out = ArrowArray{};
  try {
    auto storage =
        std::make_unique<detail::StructArrayStorage<detail::RamPerfColumns>>();
    const std::size_t n = samples.size();
    storage->columns.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
      const Sample &s = samples[i];
      storage->columns.ts_ns[i] = static_cast<uint64_t>(s.timestamp_ns);
      storage->columns.tasks_executed[i] = static_cast<uint64_t>(s.tasks_executed);
      storage->columns.tasks_stolen[i] = static_cast<uint64_t>(s.tasks_stolen);
      storage->columns.failed_steals[i] = static_cast<uint64_t>(s.failed_steals);
      storage->columns.ram_active_bytes[i] =
          static_cast<uint64_t>(s.supervisor_active_bytes);
      storage->columns.ram_capacity_bytes[i] =
          static_cast<uint64_t>(s.supervisor_capacity_bytes);
      storage->columns.alloc_misses[i] = static_cast<uint16_t>(s.alloc_misses);
      storage->columns.sentinel_isolations[i] =
          static_cast<uint16_t>(s.sentinel_isolations);
      storage->columns.bandit_arm[i] = static_cast<int32_t>(s.bandit_arm);
      storage->columns.p99_latency_us[i] = static_cast<float>(s.p99_latency_us);
      storage->columns.bandit_reward[i] = static_cast<float>(s.bandit_reward);
    }

    const int64_t len = static_cast<int64_t>(n);
    detail::init_primitive_child(*storage, 0, len, storage->columns.ts_ns.data());
    detail::init_primitive_child(*storage, 1, len,
                                 storage->columns.tasks_executed.data());
    detail::init_primitive_child(*storage, 2, len,
                                 storage->columns.tasks_stolen.data());
    detail::init_primitive_child(*storage, 3, len,
                                 storage->columns.failed_steals.data());
    detail::init_primitive_child(*storage, 4, len,
                                 storage->columns.ram_active_bytes.data());
    detail::init_primitive_child(*storage, 5, len,
                                 storage->columns.ram_capacity_bytes.data());
    detail::init_primitive_child(*storage, 6, len,
                                 storage->columns.alloc_misses.data());
    detail::init_primitive_child(*storage, 7, len,
                                 storage->columns.sentinel_isolations.data());
    detail::init_primitive_child(*storage, 8, len,
                                 storage->columns.bandit_arm.data());
    detail::init_primitive_child(*storage, 9, len,
                                 storage->columns.p99_latency_us.data());
    detail::init_primitive_child(*storage, 10, len,
                                 storage->columns.bandit_reward.data());
    detail::finalize_struct_array(storage.release(), len, out);
    return true;
  } catch (...) {
    *out = ArrowArray{};
    return false;
  }
}

// ---------------------------------------------------------------------------
// 1b. Zero-Alloc Reusable Pool for Storage TelemetrySample (Cold-Plane)
// ---------------------------------------------------------------------------
struct ReusableRamPerfStorage {
  detail::StructArrayStorage<detail::RamPerfColumns> storage{};
  std::size_t capacity{0};
  std::atomic<bool> in_use{false};

  ReusableRamPerfStorage() = default;
  ReusableRamPerfStorage(const ReusableRamPerfStorage &) = delete;
  ReusableRamPerfStorage &operator=(const ReusableRamPerfStorage &) = delete;
  ReusableRamPerfStorage(ReusableRamPerfStorage &&) = delete;
  ReusableRamPerfStorage &operator=(ReusableRamPerfStorage &&) = delete;

  void reserve(std::size_t max_rows) {
    if (max_rows > capacity) {
      storage.columns.resize(max_rows);
      capacity = max_rows;
    }
  }

  [[nodiscard]] bool is_in_use() const noexcept {
    return in_use.load(std::memory_order_acquire);
  }
};

namespace detail {

inline void release_reusable_ram_perf_array(ArrowArray *array) noexcept {
  if (!array || !array->release) {
    return;
  }
  auto *pool = static_cast<ReusableRamPerfStorage *>(array->private_data);
  if (pool) {
    for (std::size_t i = 0; i < RamPerfColumns::kCols; ++i) {
      if (pool->storage.children[i].release) {
        pool->storage.children[i].release(&pool->storage.children[i]);
      }
    }
  }
  array->buffers = nullptr;
  array->children = nullptr;
  array->n_buffers = 0;
  array->n_children = 0;
  array->private_data = nullptr;
  array->release = nullptr;
  if (pool) {
    pool->in_use.store(false, std::memory_order_release);
  }
}

} // namespace detail

template <StorageTelemetrySampleLike Sample>
[[nodiscard]] inline bool
export_storage_samples_into(std::span<const Sample> samples,
                            ReusableRamPerfStorage &pool,
                            ArrowArray *out) noexcept {
  if (!out) {
    return false;
  }
  const std::size_t n = samples.size();
  bool expected = false;
  if (n <= pool.capacity &&
      pool.in_use.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
    auto &cols = pool.storage.columns;
    uint64_t *ts = cols.ts_ns.data();
    uint64_t *exec = cols.tasks_executed.data();
    uint64_t *stolen = cols.tasks_stolen.data();
    uint64_t *fsteal = cols.failed_steals.data();
    uint64_t *ractive = cols.ram_active_bytes.data();
    uint64_t *rcap = cols.ram_capacity_bytes.data();
    uint16_t *amiss = cols.alloc_misses.data();
    uint16_t *sisol = cols.sentinel_isolations.data();
    int32_t *barm = cols.bandit_arm.data();
    float *p99 = cols.p99_latency_us.data();
    float *brew = cols.bandit_reward.data();

    for (std::size_t i = 0; i < n; ++i) {
      const Sample &s = samples[i];
      ts[i] = static_cast<uint64_t>(s.timestamp_ns);
      exec[i] = static_cast<uint64_t>(s.tasks_executed);
      stolen[i] = static_cast<uint64_t>(s.tasks_stolen);
      fsteal[i] = static_cast<uint64_t>(s.failed_steals);
      ractive[i] = static_cast<uint64_t>(s.supervisor_active_bytes);
      rcap[i] = static_cast<uint64_t>(s.supervisor_capacity_bytes);
      amiss[i] = static_cast<uint16_t>(s.alloc_misses);
      sisol[i] = static_cast<uint16_t>(s.sentinel_isolations);
      barm[i] = static_cast<int32_t>(s.bandit_arm);
      p99[i] = static_cast<float>(s.p99_latency_us);
      brew[i] = static_cast<float>(s.bandit_reward);
    }

    const int64_t len = static_cast<int64_t>(n);
    detail::init_primitive_child(pool.storage, 0, len, ts);
    detail::init_primitive_child(pool.storage, 1, len, exec);
    detail::init_primitive_child(pool.storage, 2, len, stolen);
    detail::init_primitive_child(pool.storage, 3, len, fsteal);
    detail::init_primitive_child(pool.storage, 4, len, ractive);
    detail::init_primitive_child(pool.storage, 5, len, rcap);
    detail::init_primitive_child(pool.storage, 6, len, amiss);
    detail::init_primitive_child(pool.storage, 7, len, sisol);
    detail::init_primitive_child(pool.storage, 8, len, barm);
    detail::init_primitive_child(pool.storage, 9, len, p99);
    detail::init_primitive_child(pool.storage, 10, len, brew);

    pool.storage.root_buffers[0] = nullptr;
    out->length = len;
    out->null_count = 0;
    out->offset = 0;
    out->n_buffers = 1;
    out->n_children = static_cast<int64_t>(detail::RamPerfColumns::kCols);
    out->buffers = pool.storage.root_buffers.data();
    out->children = pool.storage.child_ptrs.data();
    out->dictionary = nullptr;
    out->release = &detail::release_reusable_ram_perf_array;
    out->private_data = &pool;
    return true;
  }
  // Safe fallback if chunk exceeds pool capacity or pool is still held by consumer.
  return export_storage_samples_array(samples, out);
}

// ---------------------------------------------------------------------------
// 2. OctulipTelemetrySnapshot (56B C-ABI, 8 cols)
// ---------------------------------------------------------------------------
inline constexpr std::array<ColumnSpec, 8> kSnapshotSchemaSpecs = {{
    {"epoch_id", "L"},
    {"orders_processed", "L"},
    {"petal_slab_utilization_pct", "g"},
    {"buffer_shield_hwm_pct", "g"},
    {"lob_throughput_m_ord_s", "g"},
    {"latency_p99_9_ns", "g"},
    {"lob_mode", "I"},
    {"shield_active", "I"},
}};

[[nodiscard]] inline bool export_snapshot_schema(ArrowSchema *out) noexcept {
  return detail::build_struct_schema(kSnapshotSchemaSpecs, out);
}

[[nodiscard]] inline bool
export_snapshot_array(std::span<const OctulipTelemetrySnapshot> snapshots,
                      ArrowArray *out) noexcept {
  if (!out) {
    return false;
  }
  *out = ArrowArray{};
  try {
    auto storage =
        std::make_unique<detail::StructArrayStorage<detail::SnapshotColumns>>();
    const std::size_t n = snapshots.size();
    storage->columns.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
      const OctulipTelemetrySnapshot &s = snapshots[i];
      storage->columns.epoch_id[i] = s.epoch_id;
      storage->columns.orders_processed[i] = s.orders_processed;
      storage->columns.petal_slab_utilization_pct[i] =
          s.petal_slab_utilization_pct;
      storage->columns.buffer_shield_hwm_pct[i] = s.buffer_shield_hwm_pct;
      storage->columns.lob_throughput_m_ord_s[i] = s.lob_throughput_m_ord_s;
      storage->columns.latency_p99_9_ns[i] = s.latency_p99_9_ns;
      storage->columns.lob_mode[i] = s.lob_mode;
      storage->columns.shield_active[i] = s.shield_active;
    }

    const int64_t len = static_cast<int64_t>(n);
    detail::init_primitive_child(*storage, 0, len, storage->columns.epoch_id.data());
    detail::init_primitive_child(*storage, 1, len,
                                 storage->columns.orders_processed.data());
    detail::init_primitive_child(*storage, 2, len,
                                 storage->columns.petal_slab_utilization_pct.data());
    detail::init_primitive_child(*storage, 3, len,
                                 storage->columns.buffer_shield_hwm_pct.data());
    detail::init_primitive_child(*storage, 4, len,
                                 storage->columns.lob_throughput_m_ord_s.data());
    detail::init_primitive_child(*storage, 5, len,
                                 storage->columns.latency_p99_9_ns.data());
    detail::init_primitive_child(*storage, 6, len, storage->columns.lob_mode.data());
    detail::init_primitive_child(*storage, 7, len,
                                 storage->columns.shield_active.data());
    detail::finalize_struct_array(storage.release(), len, out);
    return true;
  } catch (...) {
    *out = ArrowArray{};
    return false;
  }
}

// ---------------------------------------------------------------------------
// 3. Flight TelemetrySample + FlightPosePayload (64B, 11 cols)
// ---------------------------------------------------------------------------
inline constexpr std::array<ColumnSpec, 11> kFlightPoseSchemaSpecs = {{
    {"rdtscp", "L"},
    {"sequence_id", "L"},
    {"epoch_id", "I"},
    {"mission_id", "I"},
    {"flags", "S"},
    {"pos_x", "f"},
    {"pos_y", "f"},
    {"pos_z", "f"},
    {"latency_ns", "f"},
    {"cross_track_cm", "f"},
    {"missed_deadlines", "I"},
}};

[[nodiscard]] inline bool export_flight_pose_schema(ArrowSchema *out) noexcept {
  return detail::build_struct_schema(kFlightPoseSchemaSpecs, out);
}

[[nodiscard]] inline bool export_flight_pose_array(
    std::span<const octulip::ext::flight::TelemetrySample> samples,
    ArrowArray *out) noexcept {
  if (!out) {
    return false;
  }
  *out = ArrowArray{};
  try {
    auto storage =
        std::make_unique<detail::StructArrayStorage<detail::FlightPoseColumns>>();
    const std::size_t n = samples.size();
    storage->columns.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
      const octulip::ext::flight::TelemetrySample &s = samples[i];
      octulip::ext::flight::FlightPosePayload pose{};
      std::memcpy(&pose, s.payload, sizeof(pose));
      storage->columns.rdtscp[i] = s.rdtscp;
      storage->columns.sequence_id[i] = s.sequence_id;
      storage->columns.epoch_id[i] = s.epoch_id;
      storage->columns.mission_id[i] = s.mission_id;
      storage->columns.flags[i] = s.flags;
      storage->columns.pos_x[i] = pose.pos_x;
      storage->columns.pos_y[i] = pose.pos_y;
      storage->columns.pos_z[i] = pose.pos_z;
      storage->columns.latency_ns[i] = pose.latency_ns;
      storage->columns.cross_track_cm[i] = pose.cross_track_cm;
      storage->columns.missed_deadlines[i] = pose.missed_deadlines;
    }

    const int64_t len = static_cast<int64_t>(n);
    detail::init_primitive_child(*storage, 0, len, storage->columns.rdtscp.data());
    detail::init_primitive_child(*storage, 1, len,
                                 storage->columns.sequence_id.data());
    detail::init_primitive_child(*storage, 2, len, storage->columns.epoch_id.data());
    detail::init_primitive_child(*storage, 3, len,
                                 storage->columns.mission_id.data());
    detail::init_primitive_child(*storage, 4, len, storage->columns.flags.data());
    detail::init_primitive_child(*storage, 5, len, storage->columns.pos_x.data());
    detail::init_primitive_child(*storage, 6, len, storage->columns.pos_y.data());
    detail::init_primitive_child(*storage, 7, len, storage->columns.pos_z.data());
    detail::init_primitive_child(*storage, 8, len,
                                 storage->columns.latency_ns.data());
    detail::init_primitive_child(*storage, 9, len,
                                 storage->columns.cross_track_cm.data());
    detail::init_primitive_child(*storage, 10, len,
                                 storage->columns.missed_deadlines.data());
    detail::finalize_struct_array(storage.release(), len, out);
    return true;
  } catch (...) {
    *out = ArrowArray{};
    return false;
  }
}

} // namespace octulip::telemetry::arrow
