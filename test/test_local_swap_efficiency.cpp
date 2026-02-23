#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <thread>
#include <vector>

#include "cache_manager.hpp"
#include "conn_pool.hpp"
#include "object.hpp"

constexpr uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024;
constexpr int kObjSize = 1024;  // 1KB object
constexpr int kNumRegions = 16;
constexpr int kNumObjsPerRegion = rosin::kLogSegmentSize / kObjSize;
constexpr int kNumObjs = kNumObjsPerRegion * kNumRegions;

struct Object {
  char data[kObjSize];

  void random_fill() {
    static std::random_device rd;
    static std::mt19937 mt(rd());
    static std::uniform_int_distribution<int> dist('A', 'z');

    for (uint32_t i = 0; i < kObjSize; i++) {
      data[i] = dist(mt);
    }
  }

  bool equal(Object& other) {
    return (strncmp(data, other.data, kObjSize) == 0);
  }
};

int main(int argc, char *argv[]) {
  auto cache_manager = rosin::CacheManager::global_cache_manager();
  cache_manager->create_pool("test", nullptr, true);
  auto pool = cache_manager->get_pool("test");
  pool->update_limit(kCachePoolSize);
  pool->update_far_limit(kCachePoolSize);
  auto allocator = pool->get_allocator();
  auto evacuator = pool->get_evacuator();

  std::atomic_int nr_errs(0);
  std::vector<std::shared_ptr<rosin::ObjectPtr>> ptrs;
  std::vector<Object> objs;

  // Firstly, alloc objs.
  for (int i = 0; i < kNumObjs; i++) {
    Object obj;
    obj.random_fill();
    auto objptr = std::make_shared<rosin::ObjectPtr>();

    if (!allocator->alloc_to(sizeof(Object), objptr.get()) ||
        !objptr->copy_from(&obj, sizeof(Object))) {
      nr_errs++;
      continue;
    }
    ptrs.push_back(objptr);
    objs.push_back(obj);
  }

  for (int i = 0; i < ptrs.size(); i++) {
    bool ret = false;
    auto ptr = ptrs[i];
    Object stored_o;
    if (!ptr->copy_to(&stored_o, sizeof(Object)) ||
        !objs[i].equal(stored_o))
      nr_errs++;
  }
  
  double copy_percent = 0.1;
  int num_reclaim_total = (kNumObjs - kNumObjsPerRegion) * (1 - copy_percent);
  int num_reclaim_per_region = num_reclaim_total / (kNumRegions - 1);
  printf("elements needed reclaim: %d\n", num_reclaim_total);
  
  int sum_alive = 0;
  int sum_access = 0;
  int sum_obj = 0;
  auto &local_list = allocator->get_segments(0);

  // Then cool down objs to be swapped out.
  for (auto it = local_list.begin(); it != local_list.end(); ++it) {
    auto segment = it->get();
    rosin::GenericPtr obj;
    int i = 0;
    int num_reclaim = num_reclaim_per_region;
    while (segment->iterate(i, obj)) {
      if (obj.is_alive())
        sum_alive++;
      if (num_reclaim > 0) {
        obj.cool_down();
        obj.cool_down();  // cool down twice here.
        num_reclaim--;
      }
      if (obj.hotness())
        sum_access++;
      sum_obj++;
    }
  }
  printf("sum_obj: %d, sum_alive: %d, sum_access: %d\n", sum_obj,
    sum_alive, sum_access);

  int reclaim_size = 0;
  auto ctx = rosin::get_conncontext();
  ctx->read(nullptr, 0ull, 0, 0); // let rdmacontext owns a rdmaclient.
  rosin::SegmentList sealed, inactives, swapped;

  // Start swap-based reclaimation.
  auto start = std::chrono::high_resolution_clock::now();
  int size = local_list.size();
  for (int i = 0; i < size; ++i) {
    auto segment = local_list.pop_front();
    assert(evacuator->migrate(segment.get(), sealed, inactives, swapped));
    segment->destroy();
    if (!swapped.empty()) {
      int ret = evacuator->swap_out(swapped, ctx.get());
      assert(ret != 0);
      reclaim_size += ret;
    }
  }
  auto end = std::chrono::high_resolution_clock::now();
  local_list.push_back(sealed); // final clean-up
  if (!inactives.empty()) {
    inactives.back()->seal();
    local_list.push_front(inactives);
  }

  auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
  std::cout << "Percent: " << copy_percent * 100
            << ", Elapsed time: " << duration.count() / reclaim_size << " microseconds"
            << ", speed: " << std::round(2 * 1000000 * reclaim_size / duration.count()) << "MB/s"
            << std::endl;

  if (nr_errs == 0)
    std::cout << "Test passed!" << std::endl;
  else
    std::cout << "nerrors: " << nr_errs << std::endl;

  return 0;
}