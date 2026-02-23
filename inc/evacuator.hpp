#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <thread>

#include "shm_types.hpp"
#include "conn_pool.hpp"
#include "segment.hpp"

namespace rosin {

class BaseSoftMemPool; // defined in base_soft_mem_pool.hpp
class LogAllocator; // defined in log.hpp
class ResourceManager; // defined in resource_manager.hpp




class GCThread {
public:
  inline GCThread(std::function<void()> func)
    : func_(func), terminated_(false), 
      thread_(&GCThread::work, this) {}

  inline ~GCThread() {
    if (thread_.joinable()) {
      terminate();
      thread_.join();
    }
  }

  void work() noexcept {
    while (!terminated_) {
      {
        std::unique_lock<std::mutex> ul(mtx_);
        if (!terminated_)
          cv_.wait(ul);
      }
      if (!terminated_)
        func_();
    }
  }

  inline void trigger() noexcept {
    std::unique_lock<std::mutex> ul(mtx_);
    cv_.notify_all();
  }

  inline void terminate() noexcept {
    terminated_ = true;
    trigger();
  }

private:
  std::function<void()> func_;
  std::mutex mtx_;
  bool terminated_;
  std::condition_variable cv_;
  std::thread thread_;
};

class Evacuator {
public:
  Evacuator(BaseSoftMemPool *pool, std::shared_ptr<ResourceManager> rmanager,
            std::shared_ptr<LogAllocator> allocator);
  ~Evacuator() = default;

  void signal_gc(StorageType st);

  void reset_nr_gced();
  std::atomic_uint_fast64_t nr_local_gced[3];
  std::atomic_uint_fast64_t nr_far_gced[3];
  std::atomic_uint_fast64_t B_local_gced[3];
  std::atomic_uint_fast64_t B_far_gced[3];
  
// private:
  void local_gc();
  void remote_gc();

  void swap_based_local_gc(SyncSegmentList *stash_list);
  void reclaim_based_local_gc(SyncSegmentList *stash_list);
  void reclaim_based_remote_gc(SyncSegmentList *stash_list);
  void force_gc(StorageType st);

  /** Segment Operations */
  float scan(Segment *segment, int active_threshold, bool deactivate);
  bool migrate(Segment *segment, SegmentList &sealed, SegmentList &cabs, SegmentList &swap_segments);
  bool evacuate(Segment *segment, SegmentList &sealed);
  bool offload(Segment *segment, SegmentList &sealed, ConnContext *ctx);
  int swap_out(SegmentList &swap_segments, ConnContext *ctx);
  bool transfer_data(GenericPtr from, GenericPtr to, 
                     std::vector<uint64_t> *records = nullptr);
private:

  BaseSoftMemPool *pool_;
  std::shared_ptr<LogAllocator> allocator_;
  std::shared_ptr<ResourceManager> rmanager_;

  std::unique_ptr<GCThread> gc_thds_[2];
};

} // namespace rosin