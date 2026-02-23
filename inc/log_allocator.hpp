#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "utils.hpp"
#include "segment.hpp"
#include "object.hpp"
#include "shm_types.hpp"

namespace rosin {

class BaseSoftMemPool; // defined in base_soft_mem_pool.hpp
class ResourceManager; // defined in resource_manager.hpp
class MetaSpaceManager; // defined in metaspace_manager.hpp

class LogAllocator {
public:
  constexpr static int32_t kAccPrecision = 32;

  LogAllocator(BaseSoftMemPool *pool, std::shared_ptr<ResourceManager> rmanager,
    std::shared_ptr<MetaSpaceManager> mmanager) noexcept;

  bool alloc_to(size_t size, ObjectPtr *dst);
  GenericPtr alloc(size_t size, uint64_t flags, int id, bool overcommit) noexcept;
  GenericPtr alloc(size_t size, uint64_t flags, SegmentList &cabs) noexcept;
  GenericPtr alloc(size_t size, uint64_t flags, SegmentList &sealed, int id, bool overcommit) noexcept;
  bool free(ObjectPtr &optr);
  SegmentPtr alloc_segment(int id, bool overcommit = false) noexcept;
  SyncSegmentList &get_segments(int id = 0) noexcept;

  static std::shared_ptr<LogAllocator> global_allocator_shared_ptr() noexcept;
  static LogAllocator *global_allocator() noexcept;
  
  // accessing internal counters
  static inline int64_t total_access_cnt() noexcept { return total_access_cnt_; }
  static inline void reset_access_cnt() noexcept { total_access_cnt_ = 0; }
  static inline int64_t total_alive_cnt() noexcept { return total_alive_cnt_; }
  static inline void reset_alive_cnt() noexcept { total_alive_cnt_ = 0; }
  static inline void count_access() noexcept {
    access_cnt_++;
    if (UNLIKELY(access_cnt_ >= kAccPrecision)) {
      total_access_cnt_ += access_cnt_;
      access_cnt_ = 0;
    }
  }
  static inline void count_alive(int val) noexcept {
    alive_cnt_ += val;
    if (UNLIKELY(alive_cnt_ >= kAccPrecision || alive_cnt_ <= -kAccPrecision)) {
      total_alive_cnt_ += alive_cnt_;
      alive_cnt_ = 0;
    }
  }

private:
  /** Management */
  BaseSoftMemPool *pool_;
  std::shared_ptr<ResourceManager> rmanager_;
  std::shared_ptr<MetaSpaceManager> mmanager_;

  /** Allocation */
  SyncSegmentList segments_[2];
  SyncSegmentList stashed_tlabs_[2];

  /** Counters */
  static std::atomic_int64_t total_access_cnt_;
  static std::atomic_int64_t total_alive_cnt_;

  /** Thread-local Variables */
  // Thread Local Allocation Buffer
  static thread_local struct TLAB {
    ~TLAB() { thd_exit(); }
    SegmentPtr seg;
  private:
    void thd_exit();
  } tlab_;
  static thread_local int32_t access_cnt_;
  static thread_local int32_t alive_cnt_;

  friend class Segment;
  friend class Evacuator;
};

} // namespace rosin