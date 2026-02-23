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

constexpr static int kMeasureTimes = 10'000; // 10K times
constexpr static bool kPartialAccess = false;
constexpr static uint64_t kRawMemAccessCycles = 170;
constexpr static uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024; // 100GB

constexpr static int kNumLargeObjs = 1'000;           // 1K objs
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

void test_softptr_read_large_cost(std::uniform_int_distribution<int> &idx_dist, 
                                  std::uniform_int_distribution<int> &off_dist, 
                                  std::vector<rosin::ObjectPtr> &objs) {
  std::random_device rd;
  std::mt19937 mt(rd());

  auto obj = std::make_unique<LargeObject>();
  auto scratch = std::make_unique<LargeObject>();

  uint64_t stt, end;
  std::vector<uint64_t> durs;
  for (int i = 0; i < kMeasureTimes; i++) {
    auto idx = idx_dist(mt);
    auto off = off_dist(mt);

    volatile data_t dst;
    stt = rosin::Time::get_cycles_stt();
    if constexpr (kPartialAccess) {
      data_t dst_;
      objs[idx].copy_to(&dst_, sizeof(dst_), off);
      dst = dst_;
    } else {
      objs[idx].copy_to(scratch->data, kLargeObjSize);
      std::memcpy(obj->data, scratch->data, kLargeObjSize);
    }
    end = rosin::Time::get_cycles_end();

    auto dur_cycles = end - stt;
    if (dur_cycles > kRawMemAccessCycles)
      durs.push_back(dur_cycles);
  }
  printf("Access soft_ptr<LargeObject> latency distribution (cycles):\n");
  print_lats(durs);
}

double test_softptr_read_large_tput(std::uniform_int_distribution<int> &idx_dist, 
                                    std::uniform_int_distribution<int> &off_dist, 
                                    std::vector<rosin::ObjectPtr> &objs) {
  std::random_device rd;
  std::mt19937 mt(rd());

  auto obj = std::make_unique<LargeObject>();
  auto scratch = std::make_unique<LargeObject>();

  auto start_time = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kMeasureTimes; i++) {
    auto idx = idx_dist(mt);
    auto off = off_dist(mt);
    
    volatile data_t dst;
    if constexpr (kPartialAccess) {
      data_t dst_;
      objs[idx].copy_to(&dst_, sizeof(dst_), off);
      dst = dst_;
    } else {
      objs[idx].copy_to(scratch->data, kLargeObjSize);
      std::memcpy(obj->data, scratch->data, kLargeObjSize);
    }

    // rosin::simulate_execute(1000);
  }
  auto end_time = std::chrono::high_resolution_clock::now();

  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
  auto throughput = kMeasureTimes * 1.0 / duration.count() / 1024 / 1024 * kLargeObjSize * 1000.0;

  return throughput;
}

void softptr_read_large_cost() {
  std::uniform_int_distribution<int> idx_dist(0, kNumLargeObjs - 1);
  std::uniform_int_distribution<int> off_dist(0, kLargeObjSize / sizeof(data_t) - 1);

  auto cmanager = rosin::CacheManager::global_cache_manager();
  cmanager->create_pool("large");
  auto pool = cmanager->get_pool("large");
  pool->update_limit(kCachePoolSize);
  auto allocator = pool->get_allocator();

  std::vector<rosin::ObjectPtr> objs;
  for (int i = 0; i < kNumLargeObjs; i++) {
    objs.emplace_back(rosin::ObjectPtr());
  }
  for (int i = 0; i < kNumLargeObjs; i++) {
    auto succ = allocator->alloc_to(kLargeObjSize, &objs[i]);
    assert(succ);
  }
  for (int i = 0; i < kNumLargeObjs; i++) {
    auto obj = std::make_unique<LargeObject>();
    auto succ = objs[i].copy_from(obj->data, kLargeObjSize);
    assert(succ);
  }

  // test_softptr_read_large_cost(idx_dist, off_dist, objs);
  
  std::vector<std::thread> thds;
  int nr_thds[] = {1, 10, 20, 40, 80};
  int measure_times = 3;
  for (int i = 0; i < 5; ++i) {
    std::cout << "multi-threads test: " << nr_thds[i] << std::endl;

    std::vector<double> thd_tputs(nr_thds[i], 0.0);

    for (int j = 0; j < measure_times; ++j) {
      for (int k = 0; k < nr_thds[i]; ++k)
        thds.emplace_back([&](int thd_num) {
          thd_tputs[thd_num] += test_softptr_read_large_tput(idx_dist, off_dist, objs);
        }, k);
      for (auto &thd : thds) thd.join();
      thds.clear();
    }

    double tput = 0.0;
    for (int j = 0; j < nr_thds[i]; ++j)
      tput += thd_tputs[j] / measure_times;
    printf("Access soft_ptr<LargeObject> throughput (MB/s):\n");
    printf("Avg. tput total %.2lf, each thread %.2lf\n", tput, tput / nr_thds[i]);
  }
}

int main(int argc, char *argv[]) {
  softptr_read_large_cost();
  return 0;
}