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
#include <future>

#include "qpair.hpp"
#include "shm_types.hpp"
#include "utils.hpp"
#include "region.hpp"

namespace rosin {

using SharedMemObj = boost::interprocess::shared_memory_object;
using MsgQueue = boost::interprocess::message_queue;
using MappedRegion = boost::interprocess::mapped_region;
// using Region = rosin::Region;

class BaseSoftMemPool; // defined in base_soft_mem_pool.hpp

class ResourceManager {
public:
  ResourceManager(BaseSoftMemPool *cpool = nullptr,
                  const std::string &daemon_name = kNameCtrlQ) noexcept;
  ~ResourceManager() noexcept;

  RegionIdx AllocRegion(bool overcommit = false) noexcept;
  RegionIdx FarAllocRegion(StorageType st, bool overcommit = false) noexcept;
  void FreeRegion(int64_t rid, StorageType st) noexcept;
  void FreeRegions(size_t size = kRegionSize, StorageType st = LOCAL_DRAM) noexcept;
  inline VRange GetRegion(int64_t region_id, StorageType st) noexcept;

  void UpdateLimit(size_t size) noexcept;
  void UpdateFarLimit(size_t size) noexcept;
  void SetWeight(float weight) noexcept;
  void SetLatCritical(bool value) noexcept;

  uint64_t NumRegionInUse(StorageType st) const noexcept;
  uint64_t NumRegionInUse_(StorageType st) const noexcept;
  
  uint64_t NumRegionLimit(StorageType st) const noexcept;
  uint64_t NumRegionLimit_(StorageType st) const noexcept;
  
  int64_t NumRegionAvail(StorageType st) const noexcept;

  void prof_nr_stats(StorageType st);
  void prof_nr_stats_(StorageType st);

  /** trigger evacuation */
  float mem_ratio(StorageType st) noexcept;
  bool need_reclaim(StorageType st) noexcept;
  bool reclaim_trigger(StorageType st) noexcept; // 默认这里收集所有内存介质的region
  int64_t reclaim_target(StorageType st) noexcept;
  int32_t reclaim_nr_thds(StorageType st) noexcept;
  int32_t reclaim_headroom(StorageType st) noexcept;

  /** profiling stats */
  void prof_alloc_tput(StorageType st);
  void prof_alloc_tput_(StorageType st);
  // called by Evacuator to calculate reclaim tput
  void prof_reclaim_stt(StorageType st);
  void prof_reclaim_stt_(StorageType st);
  void prof_reclaim_end(int nr_thds, double dur_s, StorageType st);
  void prof_reclaim_end_(int nr_thds, double dur_s, StorageType st);

  static std::shared_ptr<ResourceManager> global_manager_shared_ptr() noexcept;
  static ResourceManager *global_manager() noexcept;
  
private:
  int connect(const std::string &daemon_name = kNameCtrlQ) noexcept;
  int disconnect() noexcept;
  size_t free_region(std::shared_ptr<RegionBase> region, bool enforce, StorageType st) noexcept;

  void pressure_handler();
  // void strategy_decision();
  // void strategy_decision_();

  void do_update_limit(CtrlMsg &msg);
  void do_force_reclaim(CtrlMsg &msg);
  void do_profile_stats(CtrlMsg &msg);
  void do_disconnect(CtrlMsg &msg);

  bool reclaim(StorageType st);
  bool force_reclaim(StorageType st);

  BaseSoftMemPool *cpool_;
  uint64_t id_;
  std::mutex mtx_;
  std::condition_variable cv_;
  QPair txqp_;
  QPair rxqp_;

  std::shared_ptr<std::thread> handler_thd_;
  bool stop_;

  std::map<StorageType, std::shared_ptr<ResourceInfo>> info_map;
  std::chrono::steady_clock::time_point start_time;
};

} // namespace rosin

#include "impl/resource_manager.ipp"