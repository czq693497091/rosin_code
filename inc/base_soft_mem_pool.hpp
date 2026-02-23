#pragma once

#include "victim_cache.hpp"
#include "resource_manager.hpp"
#include "metaspace_manager.hpp"
#include "log_allocator.hpp"
#include "evacuator.hpp"
#include "shm_types.hpp"
#include "time.hpp"
// #include "daemon_types.hpp"

namespace rosin {

struct CacheStats {
  std::atomic_uint_fast64_t hits{0};
  std::atomic_uint_fast64_t local_hits{0};
  std::atomic_uint_fast64_t far_hits{0};

  std::atomic_uint_fast64_t misses{0};
  std::atomic_uint_fast64_t miss_cycles{0};
  std::atomic_uint_fast64_t miss_bytes{0};

  std::atomic_uint_fast64_t local_access_cycles{0};
  std::atomic_uint_fast64_t local_access_bytes{0};
  std::atomic_uint_fast64_t far_access_cycles{0};
  std::atomic_uint_fast64_t far_access_bytes{0};

  std::atomic_uint_fast64_t swap_out_cycles{0};
  std::atomic_uint_fast64_t swap_out_bytes{0};
  std::atomic_uint_fast64_t swap_in_cycles{0};
  std::atomic_uint_fast64_t swap_in_bytes{0};
  std::atomic_uint_fast64_t recon_cycles{0};
  std::atomic_uint_fast64_t recon_bytes{0};

  std::atomic_uint_fast64_t victim_hits{0};
  uint64_t timestamp{0};
  inline void reset() noexcept;
  inline void reset_costs() noexcept;
};

class BaseSoftMemPool {
public:
  virtual ~BaseSoftMemPool() = default;

  // Config
  inline void update_limit(size_t limit_in_bytes);
  inline void update_far_limit(size_t limit_in_bytes);
  inline void set_weight(float weight);
  inline void set_lat_critical(bool value);

  // Profiling
  inline void inc_cache_hit(StorageType st) noexcept;
  inline void inc_cache_miss() noexcept;
  inline void inc_cache_victim_hit(ObjectPtr *optr_addr = nullptr) noexcept;
  
  inline void record_access_cost(uint64_t cycles, uint64_t bytes, StorageType st) noexcept;  
  inline void record_miss_penalty(uint64_t cycles, uint64_t bytes) noexcept;
  inline void record_swap_in_cost(uint64_t cycles, uint64_t bytes) noexcept;
  inline void record_swap_out_cost(uint64_t cycles, uint64_t bytes) noexcept;
  inline void record_recon_cost(uint64_t cycles, uint64_t bytes) noexcept;
  inline void profile_stats(StatsMsg *msg = nullptr) noexcept;
  inline void set_enable_far_memory(bool enable) noexcept;
  inline void set_gc_threshold(float t1, float t2, float t3) noexcept;

  // inline void _stats_map_profile_stats(StatsMsg *msg = nullptr) noexcept;

  inline VictimCache *get_vcache() const noexcept;
  inline ResourceManager *get_rmanager() const noexcept;
  inline LogAllocator *get_allocator() const noexcept;
  inline MetaSpaceManager *get_mmanager() const noexcept;
  inline Evacuator *get_evacuator() const noexcept;

  inline std::shared_ptr<ResourceManager> get_rmanager_shared_ptr() const noexcept {
    return rmanager_;
  }
  inline std::shared_ptr<MetaSpaceManager> get_mmanager_shared_ptr() const noexcept {
    return mmanager_;
  }

  bool enable_far_memory;
  float gc_thresholds[3];

protected:
  std::string name_;
  struct CacheStats stats;
   
  std::unique_ptr<VictimCache> vcache_;
  std::shared_ptr<MetaSpaceManager> mmanager_;
  std::shared_ptr<ResourceManager> rmanager_;
  std::shared_ptr<LogAllocator> allocator_;
  std::unique_ptr<Evacuator> evacuator_;
  
  friend class CacheManager;
  friend class ResourceManager;
  friend class MetaSpaceManager;
  friend class LogAllocator;
  friend class Evacuator;
  friend class Perf;

  static constexpr uint64_t kVCacheSizeLimit = 64 * 1024 * 1024; // 64 MB
  static constexpr uint64_t kVCacheCountLimit = 500000;
};

} // namespace rosin

#include "impl/base_soft_mem_pool.ipp"