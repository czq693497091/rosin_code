#pragma once

#include <atomic>
#include <boost/interprocess/ipc/message_queue.hpp>
#include <boost/interprocess/mapped_region.hpp>
#include <boost/interprocess/shared_memory_object.hpp>
#include <condition_variable>
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <set>

#include "qpair.hpp"
#include "shm_types.hpp"
#include "utils.hpp"

// #include "cxl_region.hpp"

namespace rosin {

using SharedMemObj = boost::interprocess::shared_memory_object;
using MsgQueue = boost::interprocess::message_queue;
using MappedRegion = boost::interprocess::mapped_region;

constexpr static int32_t kMaxAllocRetry = 5;
constexpr static int32_t kMaxExpandRetry = 5;
constexpr static int32_t kReclaimRepeat = 20;
constexpr static auto kReclaimTimeout = std::chrono::milliseconds(100);  // ms
constexpr static auto kAllocRetryDelay = std::chrono::microseconds(100); // us
constexpr static int32_t kMonitorTimeout = 1;                            // seconds
constexpr static int32_t kDisconnTimeout = 3;                            // seconds
constexpr static bool kEnableFreeList = true;
constexpr static int32_t kFreeListSize = 512;

constexpr static int32_t kFarMaxAllocRetry = 5;
constexpr static int32_t kFarReclaimRepeat = 20;
constexpr static auto kFarReclaimTimeout = std::chrono::milliseconds(100);  // ms
constexpr static auto kFarAllocRetryDelay = std::chrono::microseconds(100); // us
constexpr static int32_t kFarMonitorTimeout = 1;                            // seconds
constexpr static int32_t kFarDisconnTimeout = 3;                            // seconds
constexpr static bool kFarEnableFreeList = true;
constexpr static int32_t kFarFreeListSize = 512;
constexpr static auto kLocalGCCoolDownTime = 3; // 3s允许触发一次本地垃圾回收信号

constexpr static auto kCollectingDuration = std::chrono::seconds(3);

struct RegionIdx {
  int64_t region_id;
  StorageType st;
};

class RegionBase {
public:
  RegionBase(uint64_t pid, uint64_t region_id) noexcept;
  // ~RegionBase() noexcept;
  virtual void map(void* addr = 0x0ull) noexcept = 0;
  virtual void unmap() noexcept = 0;
  virtual void free() noexcept = 0;
  virtual StorageType type() noexcept = 0;

  inline friend bool operator<(const RegionBase &lhs, const RegionBase &rhs) noexcept {
    return lhs.prid_ < rhs.prid_;
  }
  
  inline void *addr() const noexcept { return stt_addr_; }
  inline uint64_t id() const noexcept { return prid_; }
  inline int64_t size() const noexcept { return size_; }

  friend class Region;
  friend class CXLRegion;
  friend class FarRegion;
private:
  // generating unique name for the region shared memory file
  uint64_t pid_;
  uint64_t prid_; // physical memory region id
  void* stt_addr_;
  int64_t size_;  // int64_t to adapt to boost::interprocess::offset_t

  static std::atomic_int64_t global_mapped_rid_;
};

class Region : public RegionBase {
public:
  Region(uint64_t pid, uint64_t region_id) noexcept;
  ~Region();
  void map(void* addr = 0x0ull) noexcept override;
  void unmap() noexcept override;
  void free() noexcept override;
  StorageType type() noexcept override;
    
private:
  // czq: 如果假设是远内存对象则无法再使用MappedRegion
  std::unique_ptr<MappedRegion> shm_region_;     
};

class CXLRegion : public RegionBase {
public:
  CXLRegion(uint64_t pid, uint64_t region_id) noexcept;
  ~CXLRegion();
  void map(void* addr = 0x0ull) noexcept override;
  void unmap() noexcept override;
  void free() noexcept override;
  StorageType type() noexcept override;

private:
  // czq: 需要换成基于SMDK allocator的内存分配器
  std::unique_ptr<MappedRegion, std::function<void(MappedRegion *)>> shm_region_;
};

class FarRegion : public RegionBase {
public:
  FarRegion(uint64_t pid, uint64_t region_id) noexcept;
  ~FarRegion();

  void map(void* addr = 0x0ull) noexcept override;
  void unmap() noexcept override;
  void free() noexcept override;
  void set_rkey(uint32_t rkey) noexcept;
  uint32_t get_rkey() noexcept;
  StorageType type() noexcept override;
private:
  uint64_t raddr_;
  uint32_t rkey_;
};

class ResourceInfo {
public:
  ResourceInfo() : region_limit_(0), nr_pending_(0), stats_(){}
  uint64_t region_limit_;

  // 这个RegionBase可以是Region也可以是cxl region
  std::map<int64_t, std::shared_ptr<RegionBase>> region_map_;
  std::list<std::shared_ptr<RegionBase>> freelist_;           // 前面的stashed_list是针对每个allocator独自拥有的，这个是针对整个allocator所持有的

  std::atomic_int_fast64_t nr_pending_;
  // std::shared_ptr<std::thread> handler_thd_;
  // bool stop_;
  struct AllocTputStats {
    // Updated by ResourceManager
    std::atomic_int_fast64_t nr_alloced{0};
    std::atomic_int_fast64_t nr_evac_alloced{0}; // temporarily allocated by the evacuator during evacuation
    std::atomic_int_fast64_t nr_freed{0};
    uint64_t prev_time{0};
    int64_t prev_alloced{0};
    float alloc_tput{0};
    float reclaim_tput{0}; // per-evacuator-thread
    float reclaim_dur{0};  // duration of each reclamation round
    uint32_t headroom{0};
    // Updated by Evacuator
    int64_t prev_evac_alloced{0};
    int64_t prev_freed{0};
    int32_t evac_cnt{0};
    float accum_evac_dur{0};
    float accum_nr_reclaimed{0};
  } stats_;
};

} // namespace rosin
