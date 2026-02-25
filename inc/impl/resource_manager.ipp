#pragma once

namespace rosin {

static inline uint64_t get_unique_id() {
  static std::random_device rd;
  static std::mt19937 gen(rd());
  static std::uniform_int_distribution<> distr(1, 1ull << 20);

  uint64_t pid = boost::interprocess::ipcdetail::get_current_process_id();
  uint64_t rand = distr(gen);

  return (pid * 1'000'000'000'000ull) + rand;
}

inline VRange ResourceManager::GetRegion(int64_t region_id, StorageType st) noexcept {
  std::unique_lock<std::mutex> lk(mtx_);

  auto st_region_map = info_map[st]->region_map_;
  if (st_region_map.find(region_id) == st_region_map.cend())
    return VRange();
  auto &region = st_region_map[region_id];
  return VRange(region->addr(), region->size(), region->type());
}

inline uint64_t ResourceManager::NumRegionInUse(StorageType st) const noexcept {
  uint64_t region_in_use_sum = 0;
  if (st == StorageType::ALL_DRAM){
    for(auto it: ST_MAP){
      region_in_use_sum += NumRegionInUse_(it.first);
    }
    return region_in_use_sum;
  }
  else return NumRegionInUse_(st);
}

inline uint64_t ResourceManager::NumRegionInUse_(StorageType st) const noexcept {
  // std::unique_lock<std::mutex> lk(mtx_);
  /* YIFAN: NOTE: so far we don't count regions in freelist as in-use since they
   * are only for reducing IPC across client<-> daemon, and the app never uses
   * free regions until they allocate. If in the future we want to count their
   * usage, we need to enforce evacuator to skip freelist to avoid they eat up
   * application's cache portion. */
  // return region_map_.size();

  return info_map.at(st)->region_map_.size();
  // return region_map_.size() + freelist_.size();
}

inline uint64_t ResourceManager::NumRegionLimit(StorageType st) const noexcept {
  uint64_t region_limit_sum = 0;
  if(st == StorageType::ALL_DRAM){
    for(auto it: ST_MAP){
      region_limit_sum += NumRegionLimit_(it.first);
    }
    return region_limit_sum;
  }
  else return NumRegionLimit_(st);
}

inline uint64_t ResourceManager::NumRegionLimit_(StorageType st) const noexcept {
  return info_map.at(st)->region_limit_;
}

inline int64_t ResourceManager::NumRegionAvail(StorageType st) const noexcept {
  return static_cast<int64_t>(NumRegionLimit(st)) - NumRegionInUse(st);
}

inline ResourceManager *ResourceManager::global_manager() noexcept {
  return global_manager_shared_ptr().get();
}

inline void ResourceManager::prof_nr_stats(StorageType st){
  if(st == StorageType::ALL_DRAM){
    for(auto it: ST_MAP){
      // ROSIN_LOG(kDebug) << it.second << " analysis";
      prof_nr_stats_(it.first);
    }
  }
  else prof_nr_stats_(st);
}

inline void ResourceManager::prof_nr_stats_(StorageType st){
  int64_t nr_avail = NumRegionAvail(st); // limit - inUse
  int64_t nr_limit = NumRegionLimit(st);
  int64_t nr_target = reclaim_target(st);
  int64_t nr_pending = info_map[st]->nr_pending_;
  int64_t nr_headroom = reclaim_headroom(st);
  int64_t nr_inuse = NumRegionInUse(st);
  auto freelist_size = info_map[st]->freelist_.size();
  ROSIN_LOG(kInfo) 
  << ST_MAP[st] << " prof nr_stats, nr_avail: " << nr_avail 
  << ", nr_use: " << nr_inuse
  << ", nr_limit: " << nr_limit 
  << ", nr_target: " << nr_target
  << ", nr_pendding: " << nr_pending
  << ", nr_headroom: " << nr_headroom
  << ", freelist_size: " << freelist_size;
}

} // namespace rosin