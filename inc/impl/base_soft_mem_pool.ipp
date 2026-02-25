#pragma once

namespace rosin {

inline void CacheStats::reset() noexcept {
  hits = 0;
  local_hits = 0;
  far_hits = 0;

  misses = 0;
  miss_cycles = 0;
  miss_bytes = 0;

  local_access_cycles = 0;
  local_access_bytes = 0;
  far_access_cycles = 0;
  far_access_bytes = 0;

  victim_hits = 0;
}

inline void CacheStats::reset_costs() noexcept {
  swap_out_cycles = 0;
  swap_out_bytes = 0;
  swap_in_cycles = 0;
  swap_in_bytes = 0;
  recon_cycles = 0;
  recon_bytes = 0;
}

inline void BaseSoftMemPool::set_enable_far_memory(bool enable) noexcept{
  enable_far_memory = enable;
}

inline void BaseSoftMemPool::set_gc_threshold(float t1, float t2, float t3) noexcept {
  assert(t1 < t2 && t2 < t3);
  gc_thresholds[0] = t1;
  gc_thresholds[1] = t2;
  gc_thresholds[2] = t3;
}

inline void BaseSoftMemPool::update_limit(size_t limit_in_bytes) {
  rmanager_->UpdateLimit(limit_in_bytes);
}

inline void BaseSoftMemPool::update_far_limit(size_t limit_in_bytes) {
  rmanager_->UpdateFarLimit(limit_in_bytes);
}

inline void BaseSoftMemPool::set_weight(float weight) {
  rmanager_->SetWeight(weight);
}

inline void BaseSoftMemPool::set_lat_critical(bool value) {
  rmanager_->SetLatCritical(value);
}

inline void BaseSoftMemPool::inc_cache_hit(StorageType st) noexcept {
  stats.hits++;
  st == LOCAL_DRAM ? stats.local_hits++ : stats.far_hits++;
}

inline void BaseSoftMemPool::inc_cache_miss() noexcept {
  stats.misses++;
}

// 所有的数据结构里都涉及到了这个API，就对Obj访问的时候就要调用这个函数
inline void BaseSoftMemPool::inc_cache_victim_hit(
    ObjectPtr* optr_addr) noexcept {
  // ROSIN_LOG_PRINTF(kInfo, "inc_cache_victim_hit\n");
  stats.victim_hits++;
  if (optr_addr)
    vcache_->get(optr_addr);
}

inline void BaseSoftMemPool::record_miss_penalty(uint64_t cycles,
                                                 uint64_t bytes) noexcept {
  stats.miss_cycles += cycles;
  stats.miss_bytes += bytes;
}

inline void BaseSoftMemPool::record_swap_in_cost(uint64_t cycles, uint64_t bytes) noexcept {
  stats.swap_in_cycles += cycles;
  stats.swap_in_bytes += bytes;
}

inline void BaseSoftMemPool::record_swap_out_cost(uint64_t cycles, uint64_t bytes) noexcept {
  stats.swap_out_cycles += cycles;
  stats.swap_out_bytes += bytes;
}

inline void BaseSoftMemPool::record_recon_cost(uint64_t cycles, uint64_t bytes) noexcept {
  stats.recon_cycles += cycles;
  stats.recon_bytes += bytes;
}

// 只记录远内存访问的开销，要和miss的进行比较的
inline void BaseSoftMemPool::record_access_cost(uint64_t cycles,
                                                uint64_t bytes,
                                                StorageType st) noexcept {
  if (st != LOCAL_DRAM) {
    stats.far_access_cycles += cycles;
    stats.far_access_bytes += bytes;
  } else {
    stats.local_access_cycles += cycles;
    stats.local_access_bytes += bytes;
  }
}

inline VictimCache* BaseSoftMemPool::get_vcache() const noexcept {
  return vcache_.get();
}

inline LogAllocator* BaseSoftMemPool::get_allocator() const noexcept {
  return allocator_.get();
}

inline MetaSpaceManager* BaseSoftMemPool::get_mmanager() const noexcept {
  return mmanager_.get();
}

inline Evacuator* BaseSoftMemPool::get_evacuator() const noexcept {
  return evacuator_.get();
}

inline ResourceManager* BaseSoftMemPool::get_rmanager() const noexcept {
  return rmanager_.get();
}

// 这个分析应该具体的加入每种region的使用情况才对

// 这里其实应该默认分析全局的情况，即导入ALL_DRAM
inline void BaseSoftMemPool::profile_stats(StatsMsg* msg) noexcept {
  // ROSIN_LOG(kInfo) << "strategy: " << strategy_;
  auto curr_ts = Time::get_us_stt();

  auto hit_ratio = static_cast<float>(stats.hits) / (stats.hits + stats.misses);
  auto local_hit_ratio =
      static_cast<float>(stats.local_hits) / (stats.local_hits + stats.misses);
  auto far_hit_ratio =
      (stats.far_hits + stats.misses)
          ? static_cast<float>(stats.far_hits) / (stats.far_hits + stats.misses)
          : 0.0;

  auto miss_penalty =
      stats.miss_bytes
          ? (static_cast<float>(stats.miss_cycles) / stats.miss_bytes)
          : 0.0;  // miss penalty of reconstruct for unit byte

  auto local_access_cost =
      stats.local_access_bytes
          ? (static_cast<float>(stats.local_access_cycles) /
             stats.local_access_bytes)
          : 0.0;
  

  auto recon_time =
      static_cast<float>(stats.miss_cycles) / stats.misses / kCPUFreq;

  auto local_access_time = static_cast<float>(stats.local_access_cycles) /
                           stats.local_hits / kCPUFreq;
  

  auto victim_hits = stats.victim_hits.load();
  auto victim_hit_ratio = static_cast<float>(stats.hits + stats.victim_hits) /
                          (stats.hits + stats.victim_hits + stats.misses);

  // auto perf_gain = victim_hits * miss_penalty;

  auto local_perf_gain = victim_hits * miss_penalty;

  double far_access_time = 0.0;
  double far_access_cost = 0.0;
  double far_perf_gain = 0.0;
  
  if (enable_far_memory) {
    far_access_time = stats.far_hits
                             ? static_cast<float>(stats.far_access_cycles) /
                                   stats.far_hits / kCPUFreq
                             : 0.0;

    far_access_cost = stats.far_access_bytes
                             ? (static_cast<float>(stats.far_access_cycles) /
                                stats.far_access_bytes)
                             : 0.0;  // cost of far access for unit byte
    
    // far_perf_gain = local_perf_gain;
    far_perf_gain = victim_hits * (miss_penalty - far_access_cost);
  }
  

  if (msg) {
    msg->local_hits = stats.hits;
    msg->far_hits = stats.far_hits;

    msg->misses = stats.misses;
    msg->miss_penalty = miss_penalty;  // 这3个都是cycle
    msg->local_access_cost = local_access_cost;
    msg->far_access_cost = far_access_cost;  // 每byte的传输开销
    msg->recon_time = recon_time;
    // msg->far_access_time = far_access_time;
    msg->vhits = victim_hits;
  }

  // ROSIN_LOG(kInfo) << "stats.hits: " << stats.hits << ", stats.misses: " <<
  // stats.misses << ", stats.victim_hits: " << stats.victim_hits;
  // ROSIN_LOG_PRINTF(kInfo, "hits: %ld, misses: %ld, victim_hits: %ld\n",stats.hits.load(), stats.misses.load(), stats.victim_hits.load());
  if (stats.hits > 0 || stats.misses > 0 || stats.victim_hits > 0) {
    auto rmanager = get_rmanager();
    uint64_t num_region_in_use_far = 0;
    uint64_t num_region_limit_far = 0;
    if (enable_far_memory) {
      num_region_in_use_far = rmanager->NumRegionInUse(FAR_DRAM);
      num_region_limit_far = rmanager->NumRegionLimit(FAR_DRAM);

      // if (num_region_in_use_far > 200) throw std::runtime_error("Terminating process...");
    }
    ROSIN_LOG_PRINTF(
        kInfo,
        "CachePool %s:\n"
        "\t   Region used: %ld/%ld, local: %ld/%ld, far: %ld/%ld\n"
        "\t   Cache hit ratio:  %.4lf, local: %.4lf, far: %.4lf\n"

        "\t   Access cost/byte, local: %.2lf, far: %.2lf\n"
        "\t   Access cost/hit, local: %.2lf, far: %.2lf\n"
        "\t   miss penalty/byte:  %.2lf\n"
        "\t   construct time/hit:  %.2lf\n"
        "\t   hit counts:  %lu, local: %lu, far: %lu\n"
        "\t   miss counts:  %lu\n"
        "\t   Victim hit ratio: %.4lf, hit count: %lu.\n"
        // "\t   Victim hit count: %lu\n"
        "\t   perf gain, local: %.4lf, far: %.4lf\n",
        // "\t   vcache count: %lu, size: %lu\n",
        name_.c_str(), rmanager->NumRegionInUse(ALL_DRAM), rmanager->NumRegionLimit(ALL_DRAM),
        rmanager->NumRegionInUse(LOCAL_DRAM), rmanager->NumRegionLimit(LOCAL_DRAM), 
        num_region_in_use_far,num_region_limit_far, 
        hit_ratio, local_hit_ratio, far_hit_ratio,
        local_access_cost, far_access_cost, 
        local_access_time, far_access_time,
        miss_penalty, recon_time, 
        stats.hits.load(), stats.local_hits.load(), stats.far_hits.load(), 
        stats.misses.load(), 
        victim_hit_ratio, victim_hits, 
        local_perf_gain, far_perf_gain);
  }

  // if (far_perf_gain < 0 && enable_far_memory) {
  //   ROSIN_LOG_PRINTF(kInfo, "far perf gain < 0, unable the far memory for this application\n");
  //   update_far_limit(0);
  //   enable_far_memory = false;
  // }

  stats.timestamp = curr_ts;
  stats.reset();
}

}  // namespace rosin