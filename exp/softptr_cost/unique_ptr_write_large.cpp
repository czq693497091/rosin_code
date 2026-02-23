#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
#include <thread>
#include <vector>

#include "cache_manager.hpp"
#include "object.hpp"
#include "time.hpp"

#define ACCESS_ONCE(x)                                                         \
  (*static_cast<std::remove_reference<decltype(x)>::type volatile *>(&(x)))

using data_t = uint64_t;
constexpr static data_t kWriteContent = 0x1f1f1f1f'1f1f1f1full;

constexpr static int kMeasureTimes = 10'000; // 10K times
constexpr static bool kPartialAccess = false;
constexpr static uint64_t kRawMemAccessCycles = 170;
constexpr static uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024; // 100GB

constexpr static int kNumLargeObjs = 1'000;          // 1K objs
constexpr static int kLargeObjSize = 4 * 1024 * 1024; // 4MB

struct LargeObject {
  char data[kLargeObjSize];

  LargeObject() {
    static std::random_device rd;
    static std::mt19937 mt(rd());
    static std::uniform_int_distribution<int> dist('A', 'z');

    constexpr static int kFillStride = 100;
    for (uint32_t i = 0; i < kLargeObjSize / kFillStride; i++) {
      data[i * kFillStride] = dist(mt);
    }
  }
};

void print_lats(std::vector<uint64_t> &durs) {
  std::sort(durs.begin(), durs.end());
  uint64_t avg = std::reduce(durs.begin(), durs.end(), 0.0) / durs.size();
  auto median = durs[durs.size() / 2];
  auto p90 = durs[durs.size() * 9 / 10];
  auto p99 = durs[durs.size() * 99 / 100];

  printf("avg\t med\t p90\t p99\n"
         "%lu\t %lu\t %lu\t %lu\n",
         avg, median, p90, p99);
}

void test_unique_ptr_write_large_cost(std::uniform_int_distribution<int> &idx_dist,
                                      std::uniform_int_distribution<int> &off_dist,
                                      std::vector<std::unique_ptr<LargeObject>> &objs) {
  std::random_device rd;
  std::mt19937 mt(rd());

  auto obj = std::make_unique<LargeObject>();
  uint64_t stt, end;
  std::vector<uint64_t> durs;
  for (int i = 0; i < kMeasureTimes; i++) {
    auto idx = idx_dist(mt);
    auto off = off_dist(mt);

    stt = rosin::Time::get_cycles_stt();
    if constexpr (kPartialAccess) {
      data_t *ptr = reinterpret_cast<data_t *>(objs[idx].get()->data);
      ACCESS_ONCE(ptr[off]) = kWriteContent;
    } else {
      std::memcpy(objs[idx].get(), obj->data, kLargeObjSize);
    }
    end = rosin::Time::get_cycles_end();

    auto dur_cycles = end - stt;
    durs.push_back(dur_cycles);
  }
  printf("Access unique_ptr<LargeObject> latency distribution (cycles):\n");
  print_lats(durs);
}

double test_unique_ptr_write_large_tput(std::uniform_int_distribution<int> &idx_dist,
                                        std::uniform_int_distribution<int> &off_dist,
                                        std::vector<std::unique_ptr<LargeObject>> &objs) {
  std::random_device rd;
  std::mt19937 mt(rd());

  auto obj = std::make_unique<LargeObject>();
  auto start_time = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kMeasureTimes; i++) {
    auto idx = idx_dist(mt);
    auto off = off_dist(mt);

    if constexpr (kPartialAccess) {
      data_t *ptr = reinterpret_cast<data_t *>(objs[idx].get()->data);
      ACCESS_ONCE(ptr[off]) = kWriteContent;
    } else {
      std::memcpy(objs[idx].get(), obj->data, kLargeObjSize);
    }
  }
  auto end_time = std::chrono::high_resolution_clock::now();

  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
  double throughput = kMeasureTimes * 1.0 / duration.count() / 1024 / 1024 * kLargeObjSize * 1000.0;

  return throughput;
}

void unique_ptr_write_large_cost() {
  std::uniform_int_distribution<int> idx_dist(0, kNumLargeObjs - 1);
  std::uniform_int_distribution<int> off_dist(0, kLargeObjSize / sizeof(data_t) - 1);

  std::vector<std::unique_ptr<LargeObject>> objs;
  for (int i = 0; i < kNumLargeObjs; i++) {
    objs.push_back(std::make_unique<LargeObject>());
  }

  // test_unique_ptr_write_large_cost(idx_dist, off_dist, objs);

  std::vector<std::thread> thds;
  int nr_thds[] = {1, 10, 20, 40, 80};
  int measure_times = 3;
  for (int i = 0; i < 5; ++i) {
    std::cout << "multi-threads test: " << nr_thds[i] << std::endl;

    std::vector<double> thd_tputs(nr_thds[i], 0.0);

    for (int j = 0; j < measure_times; ++j) {
      for (int k = 0; k < nr_thds[i]; ++k)
        thds.emplace_back([&](int thd_num) {
          thd_tputs[thd_num] += test_unique_ptr_write_large_tput(idx_dist, off_dist, objs);
        }, k);
      for (auto &thd : thds) thd.join();
      thds.clear();
    }

    double tput = 0.0;
    for (int j = 0; j < nr_thds[i]; ++j)
      tput += thd_tputs[j] / measure_times;
    printf("Access unique_ptr<LargeObject> throughput (MB/s):\n");
    printf("Avg. tput total %.2lf, each thread %.2lf\n", tput, tput / nr_thds[i]);
  }
}

int main(int argc, char *argv[]) {
  unique_ptr_write_large_cost();
  return 0;
}