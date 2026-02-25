#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "base_soft_mem_pool.hpp"
#include "cache_manager.hpp"
#include "evacuator.hpp"
#include "logging.hpp"
#include "qpair.hpp"
#include "region.hpp"
#include "resource_manager.hpp"
#include "shm_types.hpp"
#include "time.hpp"
#include "utils.hpp"

namespace rosin {
// class CXLResourceManagerTool;

ResourceManager::ResourceManager(BaseSoftMemPool* cpool,
                                 const std::string& daemon_name) noexcept
    : cpool_(cpool),
      id_(get_unique_id()),
      txqp_(std::make_shared<QSingle>(utils::get_sq_name(daemon_name, false),
                                      false),
            std::make_shared<QSingle>(utils::get_ackq_name(daemon_name, id_),
                                      true)),
      rxqp_(std::to_string(id_), true),
      stop_(false) {
  // 用于处理事件请求的线程
  handler_thd_ = std::make_shared<std::thread>([&]() { pressure_handler(); });
  if (!cpool_)
    cpool_ = CachePool::global_cache_pool();
  assert(cpool_);
  for (auto it : ST_MAP)
    info_map[it.first] = std::make_shared<ResourceInfo>();
  connect(daemon_name);  // 连接完需要对CXLRMT进行初始化
}

ResourceManager::~ResourceManager() noexcept {
  stop_ = true;
  handler_thd_->join();

  disconnect();
  rxqp_.destroy();
  txqp_.RecvQ().destroy();
}

std::shared_ptr<ResourceManager>
ResourceManager::global_manager_shared_ptr() noexcept {
  return CachePool::global_cache_pool()->rmanager_;
}

/** trigger evacuation */

float ResourceManager::mem_ratio(StorageType st) noexcept {
  int64_t nr_inuse = NumRegionInUse(st);
  int64_t nr_limit = NumRegionLimit(st);
  if (nr_limit <= 1)
    return 0.0f;
  return 1.0f * nr_inuse / nr_limit;
}

bool ResourceManager::need_reclaim(StorageType st) noexcept {
  float ratio = mem_ratio(st);
  if (ratio >= cpool_->gc_thresholds[1])
    return true;
  if (ratio >= cpool_->gc_thresholds[0])
    return cpool_->enable_far_memory;
  return false;
}

bool ResourceManager::reclaim_trigger(StorageType st) noexcept {
  // 先假设所有介质都是enabled
  int64_t reclaim_target_sum = 0;
  if (st == StorageType::ALL_DRAM) {
    for (auto it : ST_MAP) {
      reclaim_target_sum += reclaim_target(it.first);
    }
    return reclaim_target_sum > 0;
  } else
    return reclaim_target(st) > 0;
}

int64_t ResourceManager::reclaim_target(StorageType st) noexcept {
  constexpr static float kAvailRatioThresh = 0.01;
  int64_t nr_avail = NumRegionAvail(st);  // limit - inUse
  int64_t nr_limit = NumRegionLimit(st);
  if (nr_limit <= 1)
    return 0;
  int64_t target_avail = nr_limit * kAvailRatioThresh;
  int64_t nr_to_reclaim = info_map.at(st)->nr_pending_;
  auto headroom = std::max<int64_t>(reclaim_headroom(st), target_avail);
  if (nr_avail <= headroom)
    nr_to_reclaim += std::max(headroom - nr_avail, 2l);
  nr_to_reclaim = std::min(nr_to_reclaim, nr_limit);
  return nr_to_reclaim;
}

int32_t ResourceManager::reclaim_headroom(StorageType st) noexcept {
  auto scale_factor = 5;  // 评估不同应用对于内存回收的收益，基本上都是5

  auto st_factor = st == LOCAL_DRAM ? 0.2 : 0.5;

  auto info = info_map[st].get();
  auto& st_stats = info->stats_;

  if (st_stats.alloc_tput > 1000 ||
      st_stats.alloc_tput > 8 * st_stats.reclaim_tput)
    scale_factor = 20;
  else if (st_stats.alloc_tput > 500 ||
           st_stats.alloc_tput > 6 * st_stats.reclaim_tput)
    scale_factor = 15;
  else if (st_stats.alloc_tput > 300)
    scale_factor = 10;
  auto headroom = std::min<int32_t>(
      // info->region_limit_ * 0.5,
      info->region_limit_ *
          st_factor,  // 最后默认就用了这个条件，远内存介入的情形下把这个阈值拉高
      std::max<int32_t>(
          32, scale_factor * st_stats.reclaim_dur * st_stats.alloc_tput));
  st_stats.headroom = headroom;
  return headroom;
}

int32_t ResourceManager::reclaim_nr_thds(StorageType st) noexcept {
  int32_t nr_evac_thds = kNumEvacThds;
  auto& st_stats = info_map[st]->stats_;
  if (st_stats.reclaim_tput > 1e-6) {  // having non-zero reclaim_tput
    nr_evac_thds = st_stats.alloc_tput / st_stats.reclaim_tput;
    if (nr_evac_thds < 4)
      nr_evac_thds++;
    else
      nr_evac_thds *= 2;
    nr_evac_thds = std::min<int32_t>(kNumEvacThds, nr_evac_thds);
    nr_evac_thds = std::max<int32_t>(1, nr_evac_thds);
  }
  return nr_evac_thds;
}

/** Profiling for stats */
inline void ResourceManager::prof_alloc_tput(StorageType st) {
  if (st != ALL_DRAM) {
    prof_alloc_tput_(st);
    return;
  }
  for (auto it : ST_MAP) {
    prof_alloc_tput_(it.first);
  }
}

inline void ResourceManager::prof_alloc_tput_(StorageType st) {
  auto time = Time::get_us();
  auto& st_stats = info_map[st]->stats_;
  if (st_stats.prev_time == 0) {  // init
    st_stats.prev_time = time;
    st_stats.prev_alloced = st_stats.nr_alloced;
  } else {
    auto dur_us = time - st_stats.prev_time;
    auto alloc_tput =
        (st_stats.nr_alloced - st_stats.prev_alloced) * 1e6 / dur_us;
    st_stats.alloc_tput = alloc_tput;
    st_stats.prev_time = time;
    st_stats.prev_alloced = st_stats.nr_alloced;
    ROSIN_LOG(kDebug) << ST_MAP[st] << " Allocation Tput: " << alloc_tput;
  }

  if (st_stats.accum_evac_dur > 1e-6 &&
      st_stats.accum_nr_reclaimed >= 1) {  // > 1us && reclaimed > 1 segment
    st_stats.reclaim_tput =
        st_stats.accum_nr_reclaimed / st_stats.accum_evac_dur;
    st_stats.reclaim_dur = st_stats.accum_evac_dur / st_stats.evac_cnt;
    ROSIN_LOG(kDebug) << ST_MAP[st]
                      << " Reclamation Tput: " << st_stats.reclaim_tput
                      << ", Duration: " << st_stats.reclaim_dur;
    // reset accumulated counters
    st_stats.evac_cnt = 0;
    st_stats.accum_nr_reclaimed = 0;
    st_stats.accum_evac_dur = 0;
  }
  ROSIN_LOG(kDebug) << ST_MAP[st]
                    << " Evacuator params: headroom = " << reclaim_headroom(st)
                    << ", nr_thds = " << reclaim_nr_thds(st);
}

void ResourceManager::prof_reclaim_stt(StorageType st) {
  if (st != ALL_DRAM) {
    prof_reclaim_stt_(st);
    return;
  }
  for (auto it : ST_MAP) {
    prof_reclaim_stt_(it.first);
  }
}

void ResourceManager::prof_reclaim_stt_(StorageType st) {
  auto& st_stats = info_map[st]->stats_;
  st_stats.prev_evac_alloced = st_stats.nr_evac_alloced;
  st_stats.prev_freed = st_stats.nr_freed;
}

void ResourceManager::prof_reclaim_end(int nr_thds,
                                       double dur_s,
                                       StorageType st) {
  if (st != ALL_DRAM) {
    prof_reclaim_end_(nr_thds, dur_s, st);
    return;
  }
  for (auto it : ST_MAP) {
    prof_reclaim_end_(nr_thds, dur_s, it.first);
  }
}

void ResourceManager::prof_reclaim_end_(int nr_thds,
                                        double dur_s,
                                        StorageType st) {
  auto& st_stats = info_map[st]->stats_;
  auto nr_freed = st_stats.nr_freed - st_stats.prev_freed;
  auto nr_evac_alloced = st_stats.nr_evac_alloced - st_stats.prev_evac_alloced;
  st_stats.accum_nr_reclaimed +=
      static_cast<float>(nr_freed - nr_evac_alloced) / nr_thds;
  st_stats.accum_evac_dur += static_cast<float>(dur_s);  // to us
  st_stats.evac_cnt++;
}

/** interacting with the global daemon */
int ResourceManager::connect(const std::string& daemon_name) noexcept {
  std::unique_lock<std::mutex> lk(mtx_);
  try {
    unsigned int prio;
    CtrlMsg msg;

    msg.id = id_;
    msg.op = CtrlOpCode::CONNECT;
    msg.mmsg.st = LOCAL_DRAM;
    txqp_.send(&msg, sizeof(CtrlMsg));
    int ret = txqp_.recv(&msg, sizeof(CtrlMsg));
    if (ret)
      return -1;

    if (msg.ret == CtrlRetCode::CONN_SUCC) {
      info_map[LOCAL_DRAM].get()->region_limit_ = msg.mmsg.size / kRegionSize;
      ROSIN_LOG(kInfo) << "Client " << id_ << " Connection established.";
    } else {
      ROSIN_LOG(kError) << "Connection failed.";
      abort();
    }

    if (!cpool_->enable_far_memory) {
      info_map[FAR_DRAM]->region_limit_ = 0;
      return -1;
    }

    msg.id = id_;
    msg.op = CtrlOpCode::CONNECT;
    msg.mmsg.st = FAR_DRAM;
    txqp_.send(&msg, sizeof(CtrlMsg));
    ret = txqp_.recv(&msg, sizeof(CtrlMsg));
    if (ret)
      return -1;

    if (msg.ret == CtrlRetCode::CONN_SUCC) {
      info_map[FAR_DRAM].get()->region_limit_ = msg.mmsg.size / kRegionSize;
      ROSIN_LOG(kInfo) << "Far Connection established.";
    } else {
      ROSIN_LOG(kError) << "Far Connection failed.";
      abort();
    }
  } catch (boost::interprocess::interprocess_exception& e) {
    ROSIN_LOG(kError) << e.what();
  }

  return 0;
}

int ResourceManager::disconnect() noexcept {
  // ROSIN_LOG_PRINTF(kInfo, "resource manager disconnect\n");
  std::unique_lock<std::mutex> lk(mtx_);
  try {
    unsigned int prio = 0;
    CtrlMsg msg{.id = id_, .op = CtrlOpCode::DISCONNECT};

    txqp_.send(&msg, sizeof(CtrlMsg));
    int ret = txqp_.timed_recv(&msg, sizeof(CtrlMsg), kDisconnTimeout);
    if (ret)
      return -1;
    if (msg.op == CtrlOpCode::DISCONNECT && msg.ret == CtrlRetCode::CONN_SUCC)
      ROSIN_LOG(kInfo) << "Connection destroyed.";
    else {
      ROSIN_LOG(kError) << "Disconnection failed.";
      return -1;
    }
  } catch (boost::interprocess::interprocess_exception& e) {
    ROSIN_LOG(kError) << e.what();
  }

  return 0;
}

void ResourceManager::pressure_handler() {
  ROSIN_LOG(kInfo) << "pressure handler thd is running...";

  while (!stop_) {
    CtrlMsg msg;
    if (rxqp_.timed_recv(&msg, sizeof(msg), kMonitorTimeout) != 0)
      continue;

    ROSIN_LOG(kDebug) << "PressureHandler recved msg " << msg.op;
    switch (msg.op) {
      case UPDLIMIT:  // 5
        do_update_limit(msg);
        break;
      case PROF_STATS:  // 8
        do_profile_stats(
            msg);  // TODO:
                   // 这块需要分析出每一种介质的吞吐信息，再统计一个汇总版的
        break;
      case FORCE_RECLAIM:
        do_force_reclaim(msg);
        break;
      case DISCONNECT:
        do_disconnect(msg);
      default:
        ROSIN_LOG(kError) << "Recved unknown message: " << msg.op;
    }
  }
}

void ResourceManager::do_update_limit(CtrlMsg& msg) {
  auto st = msg.mmsg.st;

  if (st == LOCAL_DRAM)
    assert(msg.mmsg.size != 0);

  auto new_region_limit = msg.mmsg.size;

  auto resource_info = info_map[st].get();
  ROSIN_LOG_PRINTF(kDebug, "%s Client %lu update limit: %lu->%lu\n",
                   ST_MAP[st].c_str(), id_, resource_info->region_limit_,
                   new_region_limit);
  resource_info->region_limit_ = new_region_limit;

  CtrlMsg ack{.op = CtrlOpCode::UPDLIMIT, .ret = CtrlRetCode::MEM_SUCC};
  if (NumRegionAvail(st) <
      0) {  // under memory pressure 这个part似乎从来没有触发过
    auto before_usage = NumRegionInUse(st);
    ROSIN_LOG_PRINTF(kInfo, "%s Memory shrinkage: %ld to reclaim (%ld->%ld).\n",
                     ST_MAP[st].c_str(), -NumRegionAvail(st),
                     NumRegionInUse(st), NumRegionLimit(st));
    if (!reclaim(st))  // failed to reclaim enough memory
      ack.ret = CtrlRetCode::MEM_FAIL;
    auto after_usage = NumRegionInUse(st);
    auto nr_reclaimed = before_usage - after_usage;
    ROSIN_LOG_PRINTF(kInfo, "%s Memory shrinkage: %ld reclaimed (%ld/%ld).\n",
                      ST_MAP[st].c_str(), nr_reclaimed, NumRegionInUse(st), NumRegionLimit(st));
  } else if (need_reclaim(st)) { // concurrent GC if needed
    cpool_->get_evacuator()->signal_gc(st);
  }

  ack.mmsg.st = st;
  ack.mmsg.size =
      resource_info->region_map_.size() + resource_info->freelist_.size();
  // ROSIN_LOG_PRINTF(kInfo, "ack.mmsg.size: %lu\n",ack.mmsg.size);
  rxqp_.send(&ack, sizeof(ack));
}

void ResourceManager::do_force_reclaim(CtrlMsg& msg) {
  auto st = msg.mmsg.st;
  auto info = info_map[st].get();
  if (st == LOCAL_DRAM)
    assert(msg.mmsg.size != 0);
  auto new_region_limit = msg.mmsg.size;
  ROSIN_LOG_PRINTF(kInfo, "%s Client %lu update limit: %lu->%lu\n",
                   ST_MAP[st].c_str(), id_, info->region_limit_,
                   new_region_limit);
  // ROSIN_LOG(kInfo) << ST_MAP[st] << " Client " << id_ << " update limit: " <<
  // info->region_limit_
  //                   << "->" << new_region_limit;
  info->region_limit_ = new_region_limit;

  force_reclaim(st);
  auto op_code = UPDLIMIT;
  CtrlMsg ack{.op = op_code, .ret = CtrlRetCode::MEM_SUCC};
  ack.mmsg.st = st;
  ack.mmsg.size = info->region_map_.size() + info->freelist_.size();
  rxqp_.send(&ack, sizeof(ack));
}

void ResourceManager::do_profile_stats(CtrlMsg& msg) {
  StatsMsg stats{0};
  cpool_->profile_stats(&stats);
  prof_alloc_tput(ALL_DRAM);

  auto& st_stats = info_map[LOCAL_DRAM]->stats_;
  stats.local_headroom = st_stats.headroom;
  rxqp_.send(&stats, sizeof(stats));
}

void ResourceManager::do_disconnect(CtrlMsg& msg) {
  stop_ = true;
  handler_thd_->join();
  ROSIN_LOG(kInfo) << "Client " << id_ << " Disconnected!";
  exit(-1);
}

bool ResourceManager::reclaim(StorageType st) {
  if (NumRegionInUse(st) > NumRegionLimit(st) + kForceReclaimThresh)
    return force_reclaim(st);
  if (NumRegionInUse(st) < NumRegionLimit(st))
    return true;

  auto info = info_map[st].get();
  info->nr_pending_++;
  cpool_->get_evacuator()->signal_gc(st);
  for (int rep = 0; rep < kReclaimRepeat; rep++) {
    {
      std::unique_lock<std::mutex> ul(mtx_);
      while (!info->freelist_.empty()) {
        auto region = info->freelist_.back();
        info->freelist_.pop_back();
        free_region(region, true, st);
      }
      cv_.wait_for(ul, kReclaimTimeout, [&] { return NumRegionAvail(st) > 0; });
    }
    if (NumRegionAvail(st) > 0)
      break;
    cpool_->get_evacuator()->signal_gc(st);
  }

  info->nr_pending_--;
  return NumRegionAvail(st) > 0;
}

bool ResourceManager::force_reclaim(StorageType st) {
  if (NumRegionInUse(st) < NumRegionLimit(st))
    return true;
  auto info = info_map[st].get();

  info->nr_pending_++;
  {
    std::unique_lock<std::mutex> ul(mtx_);
    while (!info->freelist_.empty()) {
      auto region = info->freelist_.back();
      info->freelist_.pop_back();
      free_region(region, true, st);
    }
  }
  while (NumRegionAvail(st) <= 0)
    cpool_->get_evacuator()->signal_gc(st);
  info->nr_pending_--;
  return NumRegionAvail(st) > 0;
}

void ResourceManager::SetWeight(float weight) noexcept {
  CtrlMsg msg{
      .id = id_, .op = CtrlOpCode::SET_WEIGHT, .mmsg = {.weight = weight}};
  txqp_.send(&msg, sizeof(msg));
}

void ResourceManager::SetLatCritical(bool value) noexcept {
  CtrlMsg msg{.id = id_,
              .op = CtrlOpCode::SET_LAT_CRITICAL,
              .mmsg = {.lat_critical = value}};
  txqp_.send(&msg, sizeof(msg));
}

void ResourceManager::UpdateLimit(size_t size) noexcept {
  CtrlMsg msg{.id = id_,
              .op = CtrlOpCode::UPDLIMIT_REQ,
              .mmsg = {.st = LOCAL_DRAM, .size = size}};
  txqp_.send(&msg, sizeof(msg));
}

void ResourceManager::UpdateFarLimit(size_t size) noexcept {
  CtrlMsg msg{.id = id_,
              .op = CtrlOpCode::UPDLIMIT_REQ,
              .mmsg = {.st = FAR_DRAM, .size = size}};
  txqp_.send(&msg, sizeof(msg));
}

RegionIdx ResourceManager::AllocRegion(bool overcommit) noexcept {
  int retry_cnt = 0;
retry:
  if (retry_cnt >= kMaxAllocRetry) {
    ROSIN_LOG(kDebug) << "Cannot allocate new region after " << retry_cnt
                      << " retires!";
    return {-1, ERROR_DRAM};
  }
  retry_cnt++;

  if (need_reclaim(LOCAL_DRAM)) {
    if (!overcommit && NumRegionAvail(LOCAL_DRAM) <= 0) { // block waiting for reclamation
      if (kEnableFaultHandler && retry_cnt >= kMaxAllocRetry / 2) force_reclaim(LOCAL_DRAM);
      else reclaim(LOCAL_DRAM);
    } else {
      cpool_->get_evacuator()->signal_gc(LOCAL_DRAM);
    }
  }

  // 1) Fast path. Allocate from freelist
  std::unique_lock<std::mutex> lk(mtx_);
  auto info = info_map[LOCAL_DRAM].get();
  if (!info->freelist_.empty()) {
    auto region = info->freelist_.back();
    info->freelist_.pop_back();
    region->map();  // 这里只是做一个重新的映射
    int64_t region_id = region->id();
    info->region_map_[region_id] = region;
    overcommit ? info->stats_.nr_evac_alloced++ : info->stats_.nr_alloced++;
    return {region_id, LOCAL_DRAM};
  }

  // 2) Local alloc path. Do reclamation and try local allocation again
  if (!overcommit && NumRegionAvail(LOCAL_DRAM) <= 0) {
    lk.unlock();
    std::this_thread::sleep_for(kAllocRetryDelay);
    goto retry;
  }

  // 3) Remote alloc path. Comm with daemon and try to alloc
  CtrlMsg msg{.id = id_,
              .op = overcommit ? CtrlOpCode::OVERCOMMIT : CtrlOpCode::ALLOC,
              .mmsg = {.st = LOCAL_DRAM, .size = kRegionSize}};
  txqp_.send(&msg, sizeof(msg));

  unsigned prio;
  CtrlMsg ret_msg;
  int ret = txqp_.recv(&ret_msg, sizeof(ret_msg));
  if (ret) {
    ROSIN_LOG(kError) << "Allocation error: " << ret;
    return {-1, ERROR_DRAM};
  }
  if (ret_msg.ret != CtrlRetCode::MEM_SUCC) {
    lk.unlock();
    goto retry;
  }

  int64_t region_id =
      ret_msg.mmsg.region_id;  // daemon确实回收到了内存，并告知了region_id
  assert(info->region_map_.find(region_id) == info->region_map_.cend());
  auto region = std::make_shared<Region>(id_, region_id);
  region->map(reinterpret_cast<void*>(ret_msg.mmsg.adv_addr));
  info->region_map_[region_id] = region;

  ROSIN_LOG(kDebug) << "Allocated region: " << region->addr()
                    << ", type: " << (int)region->type();
  overcommit ? info->stats_.nr_evac_alloced++ : info->stats_.nr_alloced++;
  return {region_id, LOCAL_DRAM};
}

RegionIdx ResourceManager::FarAllocRegion(StorageType st,
                                          bool overcommit) noexcept {
  int retry_cnt = 0;
retry:
  if (retry_cnt >= kFarMaxAllocRetry) {
    ROSIN_LOG(kDebug) << "Cannot allocate new region in far memory after "
                      << retry_cnt << " retires!";
    return {-1, ERROR_DRAM};
  }
  retry_cnt++;

  if (need_reclaim(FAR_DRAM)) {
    if (!overcommit && NumRegionAvail(st) <= 0) {
      if (kEnableFaultHandler && retry_cnt >= kMaxAllocRetry / 2) {
        ROSIN_LOG_PRINTF(kInfo, "far force reclaim\n");
        force_reclaim(st);
      } 
        
      else
        reclaim(st);
    } else {
      cpool_->get_evacuator()->signal_gc(st);
    }
  }

  // 1) Fast path. Allocate from freelist
  std::unique_lock<std::mutex> lk(mtx_);
  auto info = info_map[st].get();
  if (!info->freelist_.empty()) {
    auto region = info->freelist_.back();
    info->freelist_.pop_back();
    region->map();  // 这里只是做一个重新的映射
    int64_t region_id = region->id();
    info->region_map_[region_id] = region;
    overcommit ? info->stats_.nr_evac_alloced++ : info->stats_.nr_alloced++;
    // ROSIN_LOG(kInfo) << "fast region id: " << region_id;
    return {region_id, st};
  }

  // 2) Local alloc path. Do reclamation and try local allocation again
  if (!overcommit && NumRegionAvail(st) <= 0) {
    lk.unlock();
    std::this_thread::sleep_for(kAllocRetryDelay);
    goto retry;
  }

  // 3) Remote alloc path. Comm with daemon and try to alloc
  CtrlMsg msg{.id = id_,
              .op = overcommit ? CtrlOpCode::OVERCOMMIT : CtrlOpCode::ALLOC,
              .mmsg = {.st = st, .size = kRegionSize}};
  txqp_.send(&msg, sizeof(msg));
  unsigned prio;
  CtrlMsg ret_msg;
  int ret = txqp_.recv(&ret_msg, sizeof(ret_msg));

  if (ret) {
    ROSIN_LOG(kError) << "Allocation error: " << ret;
    return {-1, ERROR_DRAM};
  }

  if (ret_msg.ret != CtrlRetCode::MEM_SUCC) {
    lk.unlock();
    std::this_thread::sleep_for(kAllocRetryDelay);
    goto retry;
  }

  int64_t region_id = ret_msg.mmsg.region_id;
  uint64_t addr =
      ret_msg.mmsg.adv_addr | (RosinObjMeta::kRemoteMask << kWordShift);
  assert(info->region_map_.find(region_id) == info->region_map_.cend());
  std::shared_ptr<RegionBase> region;
  if (IS_CXL) {
    region = std::make_shared<CXLRegion>(id_, region_id);
    region->map(reinterpret_cast<void*>(addr));
  } else if (st == FAR_DRAM) {
    region = std::make_shared<FarRegion>(id_, region_id);
    static_cast<FarRegion*>(region.get())->set_rkey(ret_msg.mmsg.rkey);
    // if (IS_RDMA){
    //   auto key = (addr & ~(RosinObjMeta::kRemoteMask << kWordShift)) >>
    //   kHugePageShift; addr2rkey_map[key] = ret_msg.mmsg.rkey;
    //   ROSIN_LOG_PRINTF(kDebug, "adv_addr: %p, key: %lu, rkey: %d\n", (void*)
    //   addr, key, ret_msg.mmsg.rkey);
    // }
    region->map(reinterpret_cast<void*>(addr));
  }
  info->region_map_[region_id] = region;
  ROSIN_LOG(kDebug) << "Allocated region: " << region->addr()
                    << ", type: " << region->type();
  overcommit ? info->stats_.nr_evac_alloced++ : info->stats_.nr_alloced++;
  return {region_id, st};
}

void ResourceManager::FreeRegion(int64_t rid, StorageType st) noexcept {
  auto info = info_map[st].get();
  info->stats_.nr_freed++;
  // stats_.nr_freed++;
  std::unique_lock<std::mutex> lk(mtx_);
  auto region_iter = info->region_map_.find(rid);
  if (region_iter == info->region_map_.cend()) {
    ROSIN_LOG(kError) << "Invalid region_id " << rid;
    return;
  }
  // ROSIN_LOG(kDebug) << ST_MAP[st] << " ResourceManager FreeRegion";
  int64_t freed_bytes =
      free_region(region_iter->second, false, st);  // 在这里触发的
  if (freed_bytes == -1) {
    ROSIN_LOG(kError) << "Failed to free region " << rid;
  }
}

// 这个函数只在test里用过，可以先不关心
void ResourceManager::FreeRegions(size_t size, StorageType st) noexcept {
  std::unique_lock<std::mutex> lk(mtx_);
  size_t total_freed = 0;
  int nr_freed_regions = 0;

  auto info = info_map[st].get();
  while (!info->region_map_.empty()) {
    auto region = info->region_map_.begin()->second;
    int64_t freed_bytes = free_region(region, false, st);
    if (freed_bytes == -1) {
      ROSIN_LOG(kError) << "Failed to free region " << region->id();
      continue;
    }
    total_freed += freed_bytes;
    nr_freed_regions++;
    if (total_freed >= size)
      break;
  }
  ROSIN_LOG(kInfo) << "Freed " << nr_freed_regions << " regions ("
                   << total_freed << "bytes)";
}

/** This function is supposed to be called inside a locked section */
inline size_t ResourceManager::free_region(std::shared_ptr<RegionBase> region,
                                           bool enforce,
                                           StorageType st) noexcept {
  int64_t rid = region->id();
  uint64_t rsize = region->size();
  /* Only stash freed region into the free list when:
    *  (1) not enforce free (happen in reclamation);
    *  (2) still have avail memory budget (or else we will need to return extra
          memory allocated by the evacuator);
    *  (3) freelist is not full.
    */
  auto info = info_map[st].get();
  if (kEnableFreeList && !enforce && NumRegionAvail(st) > 0 &&
      info->freelist_.size() < kFreeListSize) {
    region->unmap();
    info->freelist_.emplace_back(region);
  } else {
    CtrlMsg msg{.id = id_,
                .op = CtrlOpCode::FREE,  // 4
                .mmsg = {.region_id = rid, .st = st, .size = rsize}};
    txqp_.send(&msg, sizeof(msg));  // 发回消息的是client

    CtrlMsg ack;
    unsigned prio;
    int ret = txqp_.recv(&ack, sizeof(ack));
    assert(ret == 0);
    if (ack.op != CtrlOpCode::FREE || ack.ret != CtrlRetCode::MEM_SUCC)
      return -1;
    ROSIN_LOG(kDebug) << "Free region " << rid << " @ " << region->addr();
  }
  info->region_map_.erase(rid);
  // region_map_.erase(rid);
  if (NumRegionAvail(st) > 0)
    cv_.notify_all();
  return rsize;
}

}  // namespace rosin