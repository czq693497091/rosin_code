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
#include "conn_pool.hpp"
#include "object.hpp"
#include "time.hpp"

#define ACCESS_ONCE(x)                                                         \
  (*static_cast<std::remove_reference<decltype(x)>::type volatile *>(&(x)))

using data_t = uint64_t;

constexpr static uint64_t kRawMemAccessCycles = 170;
constexpr static uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024;
constexpr static int kNumSmallObjs = 1024 * 1024; // 1M objs
constexpr static int kSmallObjSize = 32;

struct SmallObject {
  char data[kSmallObjSize];

  SmallObject() {
    static std::random_device rd;
    static std::mt19937 mt(rd());
    static std::uniform_int_distribution<int> dist('A', 'z');

    for (uint32_t i = 0; i < kSmallObjSize; i++) {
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

void aifmptr_write_far_small_cost() {
  static std::random_device rd;
  static std::mt19937 mt(rd());
  static std::uniform_int_distribution<int> dist(0, kNumSmallObjs - 1);

  auto cmanager = rosin::CacheManager::global_cache_manager();
  cmanager->create_pool("small", nullptr, true);
  auto pool = cmanager->get_pool("small");
  pool->update_limit(kCachePoolSize);
  pool->update_far_limit(kCachePoolSize);
  auto allocator = pool->get_allocator();

  std::vector<rosin::ObjectPtr> objs;
  for (int i = 0; i < kNumSmallObjs; i++) {
    objs.emplace_back(rosin::ObjectPtr());
  }
  for (int i = 0; i < kNumSmallObjs; i++) {
    auto succ = allocator->alloc_to(kSmallObjSize, &objs[i]);
    assert(succ);
  }
  for (int i = 0; i < kNumSmallObjs; i++) {
    SmallObject obj;
    auto succ = objs[i].copy_from(obj.data, kSmallObjSize);
    assert(succ);
  }

  auto ctx = rosin::get_conncontext();
  ctx->read(nullptr, 0ull, 0, 0); // let rdmacontext owns a rdmaclient.
  std::vector<rosin::GenericPtr> fobjs;
  for (int i = 0; i < kNumSmallObjs; i++) {
    fobjs.emplace_back(rosin::GenericPtr());
  }
  for (int i = 0; i < kNumSmallObjs; i++) {
    auto obj = objs[i].gptr();
    fobjs[i] = allocator->alloc(kSmallObjSize, obj.flags(), 1, false);
    assert(fobjs[i].is_valid());
  }

  uint64_t stt, end;
  std::vector<uint64_t> durs;
  for (int i = 0; i < kNumSmallObjs; i++) {
    auto idx = dist(mt);

    auto obj = objs[idx].gptr();
    stt = rosin::Time::get_cycles_stt();
    {
      ctx->write(obj.data(), rosin::trim_remote_bit((uint64_t)fobjs[idx].data()), kSmallObjSize, 0);
    }
    end = rosin::Time::get_cycles_end();
    auto dur_cycles = end - stt;
    if (dur_cycles > kRawMemAccessCycles)
      durs.push_back(dur_cycles);
  }
  printf("Access aifm_ptr<SmallObject> latency distribution (cycles):\n");
  print_lats(durs);
}

int main(int argc, char *argv[]) {
  aifmptr_write_far_small_cost();

  return 0;
}