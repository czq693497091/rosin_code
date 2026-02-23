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

constexpr int kNumThds = 1;
constexpr uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024;
constexpr int kNumObjs = 4096;  // 4K objects
constexpr int kObjSize = 1024;  // 1KB object

#define ENABLE_SLOW_EVACUATION false
#define ENABLE_FORCE_EVACUATION true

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

  std::vector<std::thread> threads;
  std::vector<std::shared_ptr<rosin::ObjectPtr>> ptrs[kNumThds];
  std::vector<Object> objs[kNumThds];
  std::atomic_int nr_errs(0);

  for (int tid = 0; tid < kNumThds; tid++) {
    threads.push_back(std::thread([&, tid = tid]() {
      for (int i = 0; i < kNumObjs; i++) {
        Object obj;
        obj.random_fill();
        auto objptr = std::make_shared<rosin::ObjectPtr>();

        if (!allocator->alloc_to(sizeof(Object), objptr.get()) ||
            !objptr->copy_from(&obj, sizeof(Object))) {
          nr_errs++;
          continue;
        }
        ptrs[tid].push_back(objptr);
        objs[tid].push_back(obj);
      }

      for (int i = 0; i < ptrs[tid].size(); i++) {
        bool ret = false;
        auto ptr = ptrs[tid][i];
        Object stored_o;
        if (!ptr->copy_to(&stored_o, sizeof(Object)) ||
            !objs[tid][i].equal(stored_o))
          nr_errs++;
      }
    }));
  }

  for (auto& thd : threads)
    thd.join();
  threads.clear();

  if constexpr (ENABLE_SLOW_EVACUATION) {
    rosin::SegmentList tmp_list;
    auto ctx = rosin::get_conncontext();
    auto &local_list = allocator->get_segments(0);
    auto &remote_list = allocator->get_segments(1);
    auto segment = local_list.pop_front();
    assert(segment);

    // firstly, swap out segment.
    tmp_list.push_back(segment);
    segment.reset();
    evacuator->swap_out(tmp_list, ctx.get());
    assert(tmp_list.empty()); // ensure that this segment is successfully swapped out.
    segment = remote_list.pop_front();
    assert(segment);

    int num_elements = rosin::kLogSegmentSize / kObjSize;

    int sum_alive = 0;
    int sum_access = 0;
    int sum_obj = 0;
    
    double copy_percent = 0.9;
    int num_reclaim = num_elements * (1 - copy_percent);
    printf("elements needed reclaim: %d\n", num_reclaim);
    // Then free a part of objs.
    rosin::GenericPtr obj;
    int i = 0;
    while (segment->iterate(i, obj)) {
      if (obj.is_alive())
        sum_alive++;
      if (obj.hotness())
        sum_access++;

      if (num_reclaim > 0) {
        obj.free();
        num_reclaim--;
      }

      sum_obj++;
    }
    printf("sum_obj: %d, sum_present: %d, sum_access: %d\n", sum_obj,
           sum_alive, sum_access);

    auto start = std::chrono::high_resolution_clock::now();
    evacuator->offload(segment.get(), tmp_list, ctx.get());
    auto end = std::chrono::high_resolution_clock::now();
    remote_list.push_back(tmp_list);

    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    std::cout << "Percent: " << copy_percent * 100
              << ", Elapsed time: " << duration.count() << " microseconds"
              << ", speed: " << std::round(2 * 1000000 / duration.count()) << "MB/s"
              << std::endl;
  }

  if constexpr (ENABLE_FORCE_EVACUATION) {
    rosin::SegmentList tmp_list;
    auto ctx = rosin::get_conncontext();
    auto &local_list = allocator->get_segments(0);
    auto &remote_list = allocator->get_segments(1);

    for (int i = 0; i < local_list.size(); ++i)
      tmp_list.push_back(local_list.pop_front());
    evacuator->swap_out(tmp_list, ctx.get());
    assert(tmp_list.empty());

    auto num_region_recliam = remote_list.size();
    std::cout << num_region_recliam << std::endl;
    auto start = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < remote_list.size(); ++i) {
      auto segment = remote_list.pop_front();
      segment->destroy();
    }
    auto end = std::chrono::high_resolution_clock::now();
    
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    std::cout << "Force reclaim elapsed time: " << duration.count() / num_region_recliam << " microseconds" 
    << ", speed: " << std::round(2 * 1000000 * num_region_recliam / duration.count()) << "MB/s"
    << std::endl;
  }

  if (nr_errs == 0)
    std::cout << "Test passed!" << std::endl;
  else
    std::cout << "nerrors: " << nr_errs << std::endl;

  return 0;
}