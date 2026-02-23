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

constexpr static int kMeasureTimes = 1'000'000; // 1M times
constexpr static uint64_t kRawMemAccessCycles = 170;
constexpr static uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024;

constexpr static int kNumSmallObjs = 1'000'000; // 1M objs
constexpr static int kSmallObjSize = 32;
constexpr static int kAlignedSize = 64; // cacheline aligned with header
static_assert(kSmallObjSize <= kAlignedSize, "AlignedSize is incorrect!");

struct SmallObject {
  char data[kAlignedSize];

  SmallObject() {
    static std::random_device rd;
    static std::mt19937 mt(rd());
    static std::uniform_int_distribution<int> dist('A', 'z');

    for (uint32_t i = 0; i < kAlignedSize; i++) {
      data[i] = dist(mt);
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

void test_softptr_write_small_cost(std::uniform_int_distribution<int> &dist, std::vector<rosin::ObjectPtr> &objs) {
  std::random_device rd;
  std::mt19937 mt(rd());
  
  SmallObject obj;

  uint64_t stt, end;
  std::vector<uint64_t> durs;
  for (int i = 0; i < kMeasureTimes; i++) {
    auto idx = dist(mt);

    stt = rosin::Time::get_cycles_stt();
    {
      objs[idx].copy_from(obj.data, kSmallObjSize);
    }
    end = rosin::Time::get_cycles_end();

    auto dur_cycles = end - stt;
    if (dur_cycles > kRawMemAccessCycles)
      durs.push_back(dur_cycles);
  }
  printf("Access soft_ptr<SmallObject> latency distribution (cycles):\n");
  print_lats(durs);
}

double test_softptr_write_small_tput(std::uniform_int_distribution<int> &dist, std::vector<rosin::ObjectPtr> &objs) {
  std::random_device rd;
  std::mt19937 mt(rd());

  SmallObject obj;
  
  auto start_time = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kMeasureTimes; i++) {
    auto idx = dist(mt);
    objs[idx].copy_from(obj.data, kSmallObjSize);
    // rosin::simulate_execute(0);
  }
  auto end_time = std::chrono::high_resolution_clock::now();
  // 计算吞吐量，单位为MB/s
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
  auto throughput = kMeasureTimes * kSmallObjSize * 1000.0 / duration.count() / 1024 / 1024;

  return throughput;
}


void softptr_write_small_cost() {
  std::uniform_int_distribution<int> dist(0, kNumSmallObjs - 1);

  auto cmanager = rosin::CacheManager::global_cache_manager();
  cmanager->create_pool("small");
  auto pool = cmanager->get_pool("small");
  pool->update_limit(kCachePoolSize);
  auto allocator = pool->get_allocator();

  std::vector<rosin::ObjectPtr> objs;
  for (int i = 0; i < kNumSmallObjs; i++) {
    objs.emplace_back(rosin::ObjectPtr());
  }
  for (int i = 0; i < kNumSmallObjs; i++) {
    auto succ = allocator->alloc_to(kAlignedSize, &objs[i]);
    assert(succ);
  }
  for (int i = 0; i < kNumSmallObjs; i++) {
    SmallObject obj;
    auto succ = objs[i].copy_from(obj.data, kSmallObjSize);
    assert(succ);
  }

  // test_softptr_write_small_cost(dist, objs);

  std::vector<std::thread> thds;
  int nr_thds[] = {1, 10, 20, 40, 80};
  int measure_times = 10;
  for (int i = 0; i < 5; i++) {
    std::cout << "multi-threads test: " << nr_thds[i] << std::endl;

    std::vector<double> thd_tputs(nr_thds[i], 0.0);

    for (int j = 0; j < measure_times; ++j) {
      for (int k = 0; k < nr_thds[i]; ++k)
        thds.emplace_back([&](int thd_num) {
          thd_tputs[thd_num] += test_softptr_write_small_tput(dist, objs);
        }, k);
      for (auto &thd : thds) thd.join();
      thds.clear();
    }

    double tput = 0.0;
    for (int j = 0; j < nr_thds[i]; ++j)
      tput += thd_tputs[j] / measure_times;
    printf("Access soft_ptr<SmallObject> throughput (MB/s):\n");
    printf("Avg. tput total %.2lf, each thread %.2lf\n", tput, tput / nr_thds[i]);
  }
}

int main(int argc, char *argv[]) {
  softptr_write_small_cost();
  return 0;
}