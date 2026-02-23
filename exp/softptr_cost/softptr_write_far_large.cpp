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
#include <cmath>

#include "cache_manager.hpp"
#include "conn_pool.hpp"
#include "object.hpp"
#include "time.hpp"

#define ACCESS_ONCE(x)                                                         \
  (*static_cast<std::remove_reference<decltype(x)>::type volatile *>(&(x)))

using data_t = uint64_t;

constexpr static uint64_t kRawMemAccessCycles = 170;
constexpr static uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024;
constexpr static int kNumLargeObjs = 1024; // 1K objs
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

void test_softptr_write_far_large_cost(rosin::SegmentList &list, rosin::Evacuator *evacuator) {
  auto ctx = rosin::get_conncontext();
  ctx->read(nullptr, 0ull, 0, 0);

  uint64_t stt, end;
  std::vector<uint64_t> durs;
  rosin::SegmentList swapped;
  while (!list.empty()) {
    assert(swapped.empty());
    // prepare 4 segments to be swapped out.
    swapped.push_back(list.pop_front());
    swapped.push_back(list.pop_front());
    swapped.push_back(list.pop_front());
    swapped.push_back(list.pop_front());

    stt = rosin::Time::get_cycles_stt();
    {
      evacuator->swap_out(swapped, ctx.get());
    }
    end = rosin::Time::get_cycles_end();

    auto dur_cycles = end - stt;
    dur_cycles = dur_cycles / 2;  // 2 objs are swapped out.
    durs.push_back(dur_cycles);
    durs.push_back(dur_cycles);
  }
  printf("Access soft_ptr<LargeObject> latency distribution (cycles):\n");
  print_lats(durs);
}

std::mutex list_mtx;

double test_softptr_write_far_large_tput(rosin::SegmentList &list, rosin::Evacuator *evacuator) {
  auto ctx = rosin::get_conncontext();
  ctx->read(nullptr, 0ull, 0, 0);

  int nr_swapped = 0;
  rosin::SegmentList swapped;
  auto start_time = std::chrono::high_resolution_clock::now();
  while (true) {
    assert(swapped.empty());
    
    list_mtx.lock();
    swapped.push_back(list.pop_front());
    swapped.push_back(list.pop_front());
    swapped.push_back(list.pop_front());
    swapped.push_back(list.pop_front());
    list_mtx.unlock();

    if (swapped.size() == 0) break;

    {
      nr_swapped += evacuator->swap_out(swapped, ctx.get());
    }
  }
  auto end_time = std::chrono::high_resolution_clock::now();

  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
  auto throughput = 2.0 * nr_swapped * 1000.0 / duration.count();

  return throughput;
}

void prepare_segments(std::vector<rosin::ObjectPtr> &objs, 
                      rosin::SegmentList &list, 
                      rosin::LogAllocator *allocator) {
  for (int i = 0; i < kNumLargeObjs; i++) {
    objs.emplace_back(rosin::ObjectPtr());
  }
  uint64_t mask = rosin::RosinObjMeta::kValidMask | rosin::RosinObjMeta::kLargeMask;
  for (int i = 0; i < kNumLargeObjs; i++) {
    auto obj = allocator->alloc(kLargeObjSize, mask | (uint64_t)&objs[i], list);
    objs[i] = obj;
    assert(obj.is_valid());
  }
  for (int i = 0; i < kNumLargeObjs; i++) {
    LargeObject obj;
    auto succ = objs[i].copy_from(obj.data, kLargeObjSize);
    assert(succ);
  }
}

void softptr_write_far_large_cost() {
  auto cmanager = rosin::CacheManager::global_cache_manager();
  cmanager->create_pool("large", nullptr, true);
  auto pool = cmanager->get_pool("large");
  pool->update_limit(kCachePoolSize);
  pool->update_far_limit(kCachePoolSize);
  auto allocator = pool->get_allocator();
  auto evacuator = pool->get_evacuator();

  rosin::SegmentList list;
  std::vector<rosin::ObjectPtr> objs;
  // prepare_segments(objs, list, allocator);

  // test_softptr_write_far_large_cost();

  std::vector<std::thread> thds;
  int nr_thds[] = {1, 10, 20, 40, 80};
  int measure_times = 1;
  for (int i = 0; i < 5; ++i) {
    std::cout << "multi-threads test: " << nr_thds[i] << std::endl;

    std::vector<double> thd_tputs(nr_thds[i], 0.0);

    for (int j = 0; j < measure_times; ++j) {
      objs.clear();
      list.clear();
      prepare_segments(objs, list, allocator);

      for (int k = 0; k < nr_thds[i]; ++k)
        thds.emplace_back([&](int thd_num) {
          thd_tputs[thd_num] += test_softptr_write_far_large_tput(list, evacuator);
        }, k);
      for (auto &thd : thds) thd.join();
      thds.clear();
    }

    double tput = 0.0;
    for (int j = 0; j < nr_thds[i]; ++j)
      tput += thd_tputs[j] / measure_times;
    printf("Access far soft_ptr<LargeObject> throughput (MB/s):\n");
    printf("Avg. tput total %.2lf, each thread %.2lf\n", tput, tput / nr_thds[i]);
  }
}

int main(int argc, char *argv[]) {
  softptr_write_far_large_cost();
  return 0;
}