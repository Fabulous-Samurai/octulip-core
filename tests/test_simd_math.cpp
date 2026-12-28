#include "../core/work_stealing_runtime.h"
#include "../simd/math_kernel.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <gtest/gtest.h>
#include <new> // std::align_val_t için
#include <vector>


using namespace octulip::math;

// 64-byte hizalı bellek ayırıcı (SIMD için zorunlu)
Vec3SOA create_soa(size_t count) {
  Vec3SOA data;
  data.x = static_cast<float *>(
      ::operator new(count * sizeof(float), std::align_val_t(64)));
  data.y = static_cast<float *>(
      ::operator new(count * sizeof(float), std::align_val_t(64)));
  data.z = static_cast<float *>(
      ::operator new(count * sizeof(float), std::align_val_t(64)));
  std::memset(data.x, 0, count * sizeof(float));
  std::memset(data.y, 0, count * sizeof(float));
  std::memset(data.z, 0, count * sizeof(float));
  return data;
}

void free_soa(Vec3SOA &data) {
  ::operator delete(data.x, std::align_val_t(64));
  ::operator delete(data.y, std::align_val_t(64));
  ::operator delete(data.z, std::align_val_t(64));
}

// 1. Temel SIMD Doğruluk Testi
TEST(SIMDMathTest, NormalizeCorrectness) {
  size_t count = 8; // AVX2 için 8 float (256-bit)
  Vec3SOA data = create_soa(count);

  for (size_t i = 0; i < count; ++i) {
    data.x[i] = 3.0f * (i + 1);
    data.y[i] = 4.0f * (i + 1);
    data.z[i] = 0.0f;
  }

  NormalizeVec3SOA(data, count);

  for (size_t i = 0; i < count; ++i) {
    EXPECT_NEAR(data.x[i], 0.6f, 1e-3) << "X bileşeni hatalı indeks: " << i;
    EXPECT_NEAR(data.y[i], 0.8f, 1e-3) << "Y bileşeni hatalı indeks: " << i;
    EXPECT_NEAR(data.z[i], 0.0f, 1e-3) << "Z bileşeni hatalı indeks: " << i;
  }

  free_soa(data);
}

// 2. Work-Stealing × SIMD Paralel Dağıtım Testi
struct SimdTaskData {
  Vec3SOA *chunk;
  size_t count;
  std::atomic<size_t> *counter;
};

TEST(SIMDMathTest, WorkStealingSIMDDistribution) {
  constexpr uint32_t WORKERS = 8;
  constexpr size_t CHUNKS = 100;
  constexpr size_t ELEMENTS_PER_CHUNK = 1024;

  std::vector<Vec3SOA> chunks(CHUNKS);
  std::vector<SimdTaskData> task_data(CHUNKS);
  std::atomic<size_t> processed_chunks{0};

  for (size_t i = 0; i < CHUNKS; ++i) {
    chunks[i] = create_soa(ELEMENTS_PER_CHUNK);
    for (size_t j = 0; j < ELEMENTS_PER_CHUNK; ++j) {
      chunks[i].x[j] = 3.0f;
      chunks[i].y[j] = 4.0f;
      chunks[i].z[j] = 0.0f;
    }
    task_data[i].chunk = &chunks[i];
    task_data[i].count = ELEMENTS_PER_CHUNK;
    task_data[i].counter = &processed_chunks;
  }

  octulip::core::WorkStealingRuntime runtime(WORKERS);
  runtime.start();

  for (size_t i = 0; i < CHUNKS; ++i) {
    octulip::core::OctulipTask task;
    task.fn = [](void *arg, [[maybe_unused]] uint32_t worker_id) {
      auto *data = static_cast<SimdTaskData *>(arg);
      NormalizeVec3SOA(*data->chunk, data->count);
      data->counter->fetch_add(1, std::memory_order_relaxed);
    };
    task.arg = &task_data[i];
    task.task_id = i;
    runtime.submit(task, 0);
  }

  auto start = std::chrono::high_resolution_clock::now();
  while (processed_chunks.load(std::memory_order_relaxed) < CHUNKS) {
    std::this_thread::yield();
    auto now = std::chrono::high_resolution_clock::now();
    if (std::chrono::duration<double>(now - start).count() > 5.0) {
      FAIL() << "Work-Stealing SIMD testi zaman aşımına uğradı!";
      break;
    }
  }

  runtime.stop();

  for (size_t i = 0; i < CHUNKS; ++i) {
    EXPECT_NEAR(chunks[i].x[0], 0.6f, 1e-3);
    EXPECT_NEAR(chunks[i].y[0], 0.8f, 1e-3);
  }

  for (size_t i = 0; i < CHUNKS; ++i) {
    free_soa(chunks[i]);
  }
}

// 3. V1.1.0 Aşama 3: AOS <-> SOA Dönüşüm ve Transform Testi
TEST(SIMDMathTest, AoSToSoATransformAndBack) {
  constexpr size_t COUNT =
      1000; // Tam bölünmeyen bir sayı (Tail handling testi)

  std::vector<float> aos_data(COUNT * 3);
  for (size_t i = 0; i < COUNT; ++i) {
    aos_data[i * 3] = 1.0f;     // x
    aos_data[i * 3 + 1] = 0.0f; // y
    aos_data[i * 3 + 2] = 0.0f; // z
  }

  Mat4 mat;
  std::memset(mat.m.data(), 0, sizeof(mat.m));
  mat.m[0] = 0.0f;
  mat.m[1] = 1.0f;
  mat.m[2] = 0.0f;
  mat.m[3] = 0.0f;
  mat.m[4] = 1.0f;
  mat.m[5] = 0.0f;
  mat.m[6] = 0.0f;
  mat.m[7] = 0.0f;
  mat.m[8] = 0.0f;
  mat.m[9] = 0.0f;
  mat.m[10] = 1.0f;
  mat.m[11] = 0.0f;
  mat.m[15] = 1.0f;

  Vec3SOA soa_data = create_soa(COUNT);

  AoSToSoA(aos_data.data(), COUNT, soa_data.x, soa_data.y, soa_data.z);
  TransformPointsSOA(mat, soa_data, COUNT);
  SoAToAOS(soa_data.x, soa_data.y, soa_data.z, COUNT, aos_data.data());

  for (size_t i = 0; i < COUNT; ++i) {
    EXPECT_NEAR(aos_data[i * 3], 0.0f, 1e-3);
    EXPECT_NEAR(aos_data[i * 3 + 1], 1.0f, 1e-3);
    EXPECT_NEAR(aos_data[i * 3 + 2], 0.0f, 1e-3);
  }

  free_soa(soa_data);
}

// 4. V1.1.0 Aşama 4: Branchless Çarpışma Testi
TEST(SIMDMathTest, BranchlessSphereCollision) {
  constexpr size_t COUNT =
      1005; // Tekrar 8'e tam bölünmeyen bir sayı (Tail testi)

  Vec3SOA spheres1 = create_soa(COUNT);
  Vec3SOA spheres2 = create_soa(COUNT);

  // Radyuslar için hizalı bellek
  float *radii1 = static_cast<float *>(
      ::operator new(COUNT * sizeof(float), std::align_val_t(64)));
  float *radii2 = static_cast<float *>(
      ::operator new(COUNT * sizeof(float), std::align_val_t(64)));
  float *results = static_cast<float *>(
      ::operator new(COUNT * sizeof(float), std::align_val_t(64)));

  // Senaryo:
  // 0-499 arası küreler birbirine çok yakın (ÇARPİŞMA VAR = 1.0f)
  // 500-1004 arası küreler birbirinden çok uzak (ÇARPİŞMA YOK = 0.0f)
  for (size_t i = 0; i < COUNT; ++i) {
    spheres1.x[i] = 0.0f;
    spheres1.y[i] = 0.0f;
    spheres1.z[i] = 0.0f;
    radii1[i] = 1.0f;

    spheres2.y[i] = 0.0f;
    spheres2.z[i] = 0.0f;
    if (i < 500) {
      spheres2.x[i] = 0.5f; // Mesafe 0.5, radyus toplamı 2.0 -> Çarpışma Var
      radii2[i] = 1.0f;
    } else {
      spheres2.x[i] = 100.0f; // Mesafe 100, radyus toplamı 2.0 -> Çarpışma Yok
      radii2[i] = 1.0f;
    }
  }

  // Branchless SIMD Çarpışma Kontrolünü Çalıştır
  SphereCollisionSOA(spheres1, radii1, spheres2, radii2, results, COUNT);

  // Doğrulama
  for (size_t i = 0; i < 500; ++i) {
    EXPECT_FLOAT_EQ(results[i], 1.0f) << "Çarpışma bulunamadı indeks: " << i;
  }
  for (size_t i = 500; i < COUNT; ++i) {
    EXPECT_FLOAT_EQ(results[i], 0.0f)
        << "Yanlış pozitif çarpışma indeks: " << i;
  }

  // Temizlik
  free_soa(spheres1);
  free_soa(spheres2);
  ::operator delete(radii1, std::align_val_t(64));
  ::operator delete(radii2, std::align_val_t(64));
  ::operator delete(results, std::align_val_t(64));
}

TEST(SIMDMathTest, TailZeroVectorAndCollisionBranches) {
  // count = 1 hits pure tail loop in NormalizeVec3SOA with len_sq == 0.0f.
  Vec3SOA zero_vec = create_soa(1);
  zero_vec.x[0] = 0.0f;
  zero_vec.y[0] = 0.0f;
  zero_vec.z[0] = 0.0f;
  NormalizeVec3SOA(zero_vec, 1);
  EXPECT_FLOAT_EQ(zero_vec.x[0], 0.0f);
  EXPECT_FLOAT_EQ(zero_vec.y[0], 0.0f);
  EXPECT_FLOAT_EQ(zero_vec.z[0], 0.0f);
  free_soa(zero_vec);

  // count = 2 hits pure tail loop in SphereCollisionSOA for both hit and miss.
  Vec3SOA s1 = create_soa(2);
  Vec3SOA s2 = create_soa(2);
  float radii1[2] = {2.0f, 1.0f};
  float radii2[2] = {2.0f, 1.0f};
  float results[2] = {-1.0f, -1.0f};

  s1.x[0] = 0.0f; s1.y[0] = 0.0f; s1.z[0] = 0.0f;
  s2.x[0] = 1.0f; s2.y[0] = 0.0f; s2.z[0] = 0.0f;

  s1.x[1] = 0.0f;  s1.y[1] = 0.0f; s1.z[1] = 0.0f;
  s2.x[1] = 10.0f; s2.y[1] = 0.0f; s2.z[1] = 0.0f;

  SphereCollisionSOA(s1, radii1, s2, radii2, results, 2);
  EXPECT_FLOAT_EQ(results[0], 1.0f);
  EXPECT_FLOAT_EQ(results[1], 0.0f);

  free_soa(s1);
  free_soa(s2);
}
