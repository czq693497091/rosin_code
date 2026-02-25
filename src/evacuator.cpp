#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "cache_manager.hpp"
#include "evacuator.hpp"
#include "log_allocator.hpp"
#include "logging.hpp"
#include "object.hpp"
#include "resource_manager.hpp"
#include "time.hpp"
#include "utils.hpp"
#include "resilient_func.hpp"

#define ENABLE_GC_PRINT false
#define ENABLE_SCAN_PRINT false
#define ENABLE_MIGT_PRINT false
#define ENABLE_EVAC_PRINT false
#define ENABLE_OFFLD_PRINT false

namespace rosin {

std::vector<uint64_t> ctx_write_durs;
std::vector<uint64_t> alloc_durs;
std::vector<uint64_t> swap_durs;
Evacuator::Evacuator(BaseSoftMemPool* pool,
                     std::shared_ptr<ResourceManager> rmanager,
                     std::shared_ptr<LogAllocator> allocator)
    : pool_(pool), rmanager_(rmanager), allocator_(allocator) {
  gc_thds_[0] = std::make_unique<GCThread>([this] { local_gc(); });
  gc_thds_[1] = std::make_unique<GCThread>([this] { remote_gc(); });
  reset_nr_gced();
}

void Evacuator::signal_gc(StorageType st) {
  if (st == LOCAL_DRAM)
    gc_thds_[0]->trigger();
  else if (st == FAR_DRAM)
    gc_thds_[1]->trigger();
}

void Evacuator::reset_nr_gced() {
  for (int i = 0; i < 3; i++) {
    nr_local_gced[i] = 0;
    nr_far_gced[i] = 0;
    B_local_gced[i] = 0;
    B_far_gced[i] = 0;
  }
}

void Evacuator::local_gc() {
  // 1) get in-used memory ratio.
  float ratio = rmanager_->mem_ratio(LOCAL_DRAM);

  // 2) select gc strategy.
  int strategy = -1;
  std::function<void(SyncSegmentList *)> gc_worker = nullptr;
  if (pool_->enable_far_memory && ratio >= pool_->gc_thresholds[0] && ratio < pool_->gc_thresholds[1]) {
    gc_worker = [this](SyncSegmentList *list) {
      swap_based_local_gc(list); };
    strategy = 0;
  } else if (ratio >= pool_->gc_thresholds[1] && ratio < pool_->gc_thresholds[2]) {
    gc_worker = [this](SyncSegmentList *list) {
      reclaim_based_local_gc(list); };
    strategy = 1;
  } else if (ratio >= pool_->gc_thresholds[2]) {
    gc_worker = [this](SyncSegmentList *list) {
      force_gc(LOCAL_DRAM); };
    strategy = 2;
  }

  // 3) start gc.
  if (gc_worker) {
    SyncSegmentList stash_list;
    std::vector<std::thread> workers;
    int nr_workers = rmanager_->reclaim_nr_thds(LOCAL_DRAM);
    workers.reserve(nr_workers);

    rmanager_->prof_reclaim_stt(LOCAL_DRAM);
    auto stt = chrono_utils::now();

    for (int tid = 0; tid < nr_workers; ++tid)
      workers.emplace_back(gc_worker, &stash_list);
    for (auto& worker : workers)
      worker.join();
    workers.clear();

    while (!stash_list.empty()) {
      auto segment = stash_list.pop_front();
      auto active_ratio = scan(segment.get(), 0, false);

      if (active_ratio > 0) {
        allocator_->segments_[0].push_back(segment);
      } else { 
        segment->destroy();
        if (strategy != 0) {
          ++nr_local_gced[strategy];
          B_local_gced[strategy] += kHugePageSize;
        }
      }
    }

    auto end = chrono_utils::now();
    rmanager_->prof_reclaim_end(
      nr_workers, chrono_utils::duration(stt, end), LOCAL_DRAM);
  }
}

void Evacuator::remote_gc() {
  if (!pool_->enable_far_memory)
    return ;
  
  // 1) get in-used memory ratio.
  float ratio = rmanager_->mem_ratio(FAR_DRAM);

  // 2) select gc strategy.
  int strategy = -1;
  std::function<void(SyncSegmentList *)> gc_worker = nullptr;
  if (ratio >= pool_->gc_thresholds[0] && ratio < pool_->gc_thresholds[2]) {
    gc_worker = [this](SyncSegmentList *list) {
      reclaim_based_remote_gc(list); };
    strategy = 0;
  } else if (ratio >= pool_->gc_thresholds[2]) {
    gc_worker = [this](SyncSegmentList *list) {
      force_gc(FAR_DRAM); };
    strategy = 2;
  }

  // 3) start gc.
  if (gc_worker) {
    SyncSegmentList stash_list;
    std::vector<std::thread> workers;
    int nr_workers = rmanager_->reclaim_nr_thds(FAR_DRAM);
    workers.reserve(nr_workers);

    rmanager_->prof_reclaim_stt(FAR_DRAM);
    auto stt = chrono_utils::now();

    for (int tid = 0; tid < nr_workers; ++tid)
      workers.emplace_back(gc_worker, &stash_list);
    for (auto& worker : workers)
      worker.join();
    workers.clear();

    while (!stash_list.empty()) {
      auto segment = stash_list.pop_front();
      auto active_ratio = scan(segment.get(), 0, false);

      if (active_ratio > 0) {
        allocator_->segments_[1].push_back(segment);
      } else { 
        segment->destroy();
        nr_far_gced[strategy]++;
        B_far_gced[strategy] += kHugePageSize;
      }
    }

    auto end = chrono_utils::now();
    rmanager_->prof_reclaim_end(nr_workers, chrono_utils::duration(stt, end),
                                FAR_DRAM);
  }
}

void Evacuator::swap_based_local_gc(SyncSegmentList *stash_list) {
  auto& segments = allocator_->segments_[0];
  SegmentList sealed;
  SegmentList inactives;
  SegmentList swapped;
  auto ctx = get_conncontext(true);
  float active_ratio;
  bool destroy;

  // counters
  int nr_skipped = 0;
  int nr_scanned = 0;
  int nr_migted = 0;
  int nr_delayed = 0;
  int nr_swapped = 0;

  auto stt = chrono_utils::now();
  for (float r = rmanager_->mem_ratio(LOCAL_DRAM);
       pool_->enable_far_memory && r >= pool_->gc_thresholds[0] - 0.1 && r < pool_->gc_thresholds[1];
       r = rmanager_->mem_ratio(LOCAL_DRAM)) {
    // 1) grab a segment.
    auto segment = segments.pop_front();
    if (!segment) {
      nr_skipped++;
      if (nr_skipped > rmanager_->NumRegionLimit(LOCAL_DRAM))
        break;
      continue;
    }

    // 2) get active ratio.
    active_ratio = scan(segment.get(), 1, true);
    nr_scanned++;

    // 3) do <90% judge.
    if (active_ratio >= kAliveThreshHigh) {
      segments.push_back(segment);
      continue;
    }

    // 4) migrate actives and inactives.
    destroy = migrate(segment.get(), sealed, inactives, swapped);
    if (destroy) {
      segment->destroy();
      nr_migted++;
    } else {
      stash_list->push_back(segment);
      nr_delayed++;
    }

    if (!sealed.empty()) {
      segment = sealed.pop_back();
      segments.push_back(sealed);
      if (segment->sealed()) segments.push_back(segment);
      else sealed.push_back(segment);
    }

    // 5) swap out inactives.
    if (!swapped.empty()) {
      int ret = swap_out(swapped, ctx.get());
      if (ret != 0) {
        nr_swapped += ret;
        nr_local_gced[0] += ret;
        B_local_gced[0] += kHugePageSize;
      } else {
        inactives.push_front(swapped);
        break;
      }
    }
  }
  auto end = chrono_utils::now();

  if (!inactives.empty()) {
    inactives.back()->seal();
    segments.push_front(inactives);
  }

  if (ENABLE_GC_PRINT && nr_scanned)
    ROSIN_LOG_PRINTF(kInfo, 
      "GC: %d scanned, %d migrated, %d delayed, %d swapped (%lfs).\n", 
      nr_scanned, nr_migted, nr_delayed, nr_swapped, chrono_utils::duration(stt, end));
}

void Evacuator::reclaim_based_local_gc(SyncSegmentList *stash_list) {
  auto& segments = allocator_->segments_[0];
  SegmentList sealed;
  float active_ratio;
  bool destroy;

  // counters
  int nr_skipped = 0;
  int nr_scanned = 0;
  int nr_evaced = 0;
  int nr_delayed = 0;

  auto stt = chrono_utils::now();
  for (float r = rmanager_->mem_ratio(LOCAL_DRAM);
       r >= pool_->gc_thresholds[0] - 0.1 && r < pool_->gc_thresholds[2]; 
       r = rmanager_->mem_ratio(LOCAL_DRAM)) {
    // 1) grab a segment.
    auto segment = segments.pop_front();
    if (!segment) {
      nr_skipped++;
      if (nr_skipped > rmanager_->NumRegionLimit(LOCAL_DRAM))
        break;
      continue;
    }

    // 2) get active ratio.
    active_ratio = scan(segment.get(), 1, true);
    nr_scanned++;

    // 3) do <90% judge.
    if (active_ratio >= kAliveThreshHigh) {
      segments.push_back(segment);
      continue;
    }

    // 4) evacuate actives and free inactives.
    destroy = active_ratio == 0 || evacuate(segment.get(), sealed);
    if (destroy) {
      segment->destroy();
      nr_evaced++;
      nr_local_gced[1]++;
      B_local_gced[1] += (kHugePageSize * (1 - active_ratio));
    } else {
      stash_list->push_back(segment);
      nr_delayed++;
    }

    if (!sealed.empty()) {
      segment = sealed.pop_back();
      segments.push_back(sealed);
      if (segment->sealed()) segments.push_back(segment);
      else sealed.push_back(segment);
    }
  }
  auto end = chrono_utils::now();
  if (ENABLE_GC_PRINT && nr_scanned) 
    ROSIN_LOG_PRINTF(kInfo, 
      "GC: %d scanned, %d evaced, %d delayed (%lfs).\n", 
      nr_scanned, nr_evaced, nr_delayed, chrono_utils::duration(stt, end));
}

void Evacuator::force_gc(StorageType st) {
  if (!kEnableFaultHandler)
    return;

  auto& segments = st == LOCAL_DRAM 
    ? allocator_->segments_[0]
    : allocator_->segments_[1];
  // counters
  int nr_force_reclaimed = 0;

  auto stt = chrono_utils::now();
  while (rmanager_->mem_ratio(st) > 0.8) {
    auto segment = segments.pop_front();
    if (!segment)
      break;
    if (segment.use_count() != 1)
      ROSIN_LOG(kError) << segment << " " << segment.use_count();
    assert(segment.use_count() <= 2);
    segment->destroy();
    nr_force_reclaimed++;
  }
  auto end = chrono_utils::now();

  if (st == LOCAL_DRAM) {
    nr_local_gced[2] += nr_force_reclaimed;
    B_local_gced[2] += nr_force_reclaimed * kHugePageSize;
  }
  else {
    nr_far_gced[2] += nr_force_reclaimed;
    B_far_gced[2] += nr_force_reclaimed * kHugePageSize;
  }
        
  if (ENABLE_GC_PRINT && nr_force_reclaimed)
    ROSIN_LOG_PRINTF(kInfo, 
      "%s GC: %d force reclaimed (%lfs).\n", ST_MAP[st].c_str(),
      nr_force_reclaimed, chrono_utils::duration(stt, end));
}

void Evacuator::reclaim_based_remote_gc(SyncSegmentList *stash_list) {
  auto& segments = allocator_->segments_[1];
  SegmentList sealed;
  auto ctx = get_conncontext(true);
  float active_ratio;
  bool destroy;

  // counters
  int nr_skipped = 0;
  int nr_scanned = 0;
  int nr_evaced = 0;
  int nr_delayed = 0;

  auto stt = chrono_utils::now();
  for (float r = rmanager_->mem_ratio(FAR_DRAM);
       r >= pool_->gc_thresholds[0] - 0.1 && r < pool_->gc_thresholds[2]; 
       r = rmanager_->mem_ratio(FAR_DRAM)) {
    if (nr_scanned >= segments.size())
      break;

    // 1) grab a segment.
    auto segment = segments.pop_front();
    if (!segment) {
      nr_skipped++;
      if (nr_skipped > rmanager_->NumRegionLimit(FAR_DRAM))
        break;
      continue;
    }

    // 2) get active ratio.
    active_ratio = scan(segment.get(), 0, false);
    nr_scanned++;

    // 3) do <90% judge.
    if (active_ratio >= kAliveThreshHigh) {
      segments.push_back(segment);
      continue;
    }

    // 4) offload.
    destroy = active_ratio == 0 || offload(segment.get(), sealed, ctx.get());
    if (destroy) {
      segment->destroy();
      nr_evaced++;
      nr_far_gced[0]++;
      B_far_gced[0] += (kHugePageSize * (1 - active_ratio));
    } else {
      stash_list->push_back(segment);
      nr_delayed++;
    }
    
    if (!sealed.empty()) {
      segment = sealed.pop_back();
      segments.push_back(sealed);
      if (segment->sealed()) segments.push_back(segment);
      else sealed.push_back(segment);
    }
  }
  auto end = chrono_utils::now();

  if (ENABLE_GC_PRINT && nr_scanned)
    ROSIN_LOG_PRINTF(kInfo, 
      "GC: %d scanned, %d evaced, %d delayed (%lfs).\n", 
      nr_scanned, nr_evaced, nr_delayed, chrono_utils::duration(stt, end));
}

float Evacuator::scan(Segment* segment, int active_threshold, bool deactivate) {
  size_t active_bytes = 0;
  int i = 0;
  GenericPtr obj;

  while (segment->iterate(i, obj)) {
    if (!obj.is_alive())
      continue;

    auto head = obj.head();
    if (!head.is_valid())
      continue;

    if (!head.contains(obj)) {
      obj.free();
      continue;
    }

    if (!head.is_alive())
      continue;

    if (head.hotness() < active_threshold)
      continue;
    
    active_bytes += obj.size();

    if (deactivate && obj.is_head())
      obj.cool_down();
  }

  auto active_ratio = 1.0f * active_bytes / kLogSegmentSize;

  if (ENABLE_SCAN_PRINT)
    ROSIN_LOG_PRINTF(kInfo,
      "SCAN: %ld active bytes, %ld inactive bytes, %.2f active ratio.\n",
      active_bytes, kLogSegmentSize - active_bytes, active_ratio);

  return active_ratio;
}

bool Evacuator::evacuate(Segment* segment, SegmentList &sealed) {
  int nr_alive_contd = 0;
  GenericPtr *owner = nullptr;
  int i = 0;
  GenericPtr obj;

  while (segment->iterate(i, obj)) {
    uint64_t obj_flags = obj.flags();
    if (!obj.is_alive())
      continue;

    if (!obj.is_head()) {
      nr_alive_contd++;
      continue;
    }

    // free inactive objects.
    if (obj.hotness() < 1) {
      owner = obj.owner();
      obj.free_all();
      // if (owner) owner->reset();
      continue;
    }
    
    size_t obj_size = 0;
    bool complete = obj.full_size(obj_size);
    if (!complete) {
      owner = obj.owner();
      obj.free_all();
      // if (owner) owner->reset();
      continue;
    }

    // realloc active objects.
    GenericPtr sub = allocator_->alloc(
      obj_size, obj_flags & ~RosinObjMeta::kStateMask & ~RosinObjMeta::kRrefMask, 
      sealed, segment->id(), true);
    
    // fail only when object has been freed.
    if (!obj.set_evacuate()) {
      sub.free_all();
      continue;
    }

    transfer_data(obj, sub);
    owner = obj.owner();
    if (owner) {
      sub.set_owner(*owner);
      *owner = sub;
    } else {
      sub.free_all();
    }

    obj.end_evacuate();
    obj.free_all();
  }

  return !nr_alive_contd;
}

bool Evacuator::offload(Segment* segment, SegmentList &sealed, ConnContext *ctx) {
  int nr_alive_contd = 0;
  std::vector<GenericPtr> olds, news;
  GenericPtr *owner = nullptr;
  int i = 0;
  GenericPtr obj;

  while (segment->iterate(i, obj)) {
    uint64_t obj_flags = obj.flags();
    if (!obj.is_alive())
      continue;

    if (!obj.is_head()) {
      nr_alive_contd++;
      continue;
    }

    size_t obj_size = 0;
    bool complete = obj.full_size(obj_size);
    if (!complete) {
      owner = obj.owner();
      obj.free_all();
      // if (owner) owner->reset();
      continue;
    }

    GenericPtr sub = allocator_->alloc(
      obj_size, obj_flags & ~RosinObjMeta::kStateMask, 
      sealed, segment->id(), true);

    // stash olds and news
    olds.push_back(obj);
    news.push_back(sub);
  }

  if (olds.size() == 0) // no offload
    return !nr_alive_contd;
  
  std::vector<uint64_t> plan;
  for (int i = 0; i < olds.size(); ++i)
    transfer_data(olds[i], news[i], &plan);
  ctx->offload(plan);

  for (int i = 0; i < olds.size(); ++i) {
    // fail only when object has been swapped in.
    if (!olds[i].set_evacuate()) {
      news[i].free_all();
      continue;
    }

    owner = olds[i].owner();
    if (owner) {
      news[i].set_owner(*owner);
      *owner = news[i];
    } else {
      news[i].free_all();
    }

    olds[i].end_evacuate();
    olds[i].free_all();
  }

  return !nr_alive_contd;
}

bool Evacuator::migrate(Segment* segment, SegmentList &sealed, SegmentList &cabs, SegmentList &swaps) {
  int nr_alive_contd = 0;
  GenericPtr *owner = nullptr;
  int i = 0;
  GenericPtr obj;

  while (segment->iterate(i, obj)) {
    uint64_t obj_flags = obj.flags();
    if (!obj.is_alive())
      continue;

    if (!obj.is_head()) {
      nr_alive_contd++;
      continue;
    }
    
    size_t obj_size = 0;
    bool complete = obj.full_size(obj_size);
    if (!complete) {
      owner = obj.owner();
      obj.free_all();
      // if (owner) owner->reset();
      continue;
    }

    if (obj.hotness() >= 1) {  // actives
      GenericPtr sub = allocator_->alloc(
        obj_size, obj_flags & ~RosinObjMeta::kStateMask, 
        sealed, segment->id(), true);

      // fail only when mutator frees this object.
      if (!obj.set_evacuate()) {
        sub.free_all();
        continue;
      }
      
      transfer_data(obj, sub);
      owner = obj.owner();
      if (owner) {
        sub.set_owner(*owner);
        *owner = sub;
      } else {
        sub.free_all();
      }

      obj.end_evacuate();
      obj.free_all();
    } else {  // inactives
      size_t prev_cabs_size = cabs.size();
      
      GenericPtr sub = allocator_->alloc(
        obj_size, obj_flags & ~RosinObjMeta::kStateMask, cabs);
      
      // fail only when mutator frees this object.
      if (!obj.set_evacuate()) {
        sub.free_all();
        continue;
      }

      bool transfer_succ = transfer_data(obj, sub);
      assert(transfer_succ);
      owner = obj.owner();
      if (owner) {
        sub.set_owner(*owner);
        *owner = sub;
      } else {
        sub.free_all();
      }

      obj.end_evacuate();
      obj.free_all();

      // 5) move cabs to swaps.
      if (!sub.is_large()) {
        auto seg = cabs.pop_back();
        if (seg->sealed()) {
          swaps.push_back(cabs);
          swaps.push_back(seg);
          seg.reset();
        } else if (prev_cabs_size != cabs.size() + 1) {
          swaps.push_back(cabs);
        }
        cabs.push_back(seg);
      } else {
        auto seg = cabs.pop_back();
        if (seg->sealed() || seg->almost_full() || cabs.size() >= 5) {
          seg->seal();
          swaps.push_back(cabs);
          swaps.push_back(seg);
          seg.reset();
        }
        cabs.push_back(seg);
      }
    }
  }

  return !nr_alive_contd;
}

int Evacuator::swap_out(SegmentList& swaps, ConnContext *ctx) {
  if (!pool_->enable_far_memory)
    return 0;
  uint64_t t1, t2, t11, t12;

  int ret = swaps.size();
  assert(ret != 0);
  SegmentList allocs;
  std::vector<GenericPtr> generic_ptrs;

  auto stt = Time::get_cycles_stt();

  // 1) prepare swap.
  for (auto it = swaps.begin(); it != swaps.end(); ++it) {
    auto segment = it->get();
    int j = 0;
    GenericPtr obj;
    while (segment->iterate(j, obj)) {
      if (!obj.is_head() || !obj.is_alive())
        continue;
      generic_ptrs.push_back(obj);
    }
  }

  // 2) enter swap phase-1.
  for (int i = 0; i < generic_ptrs.size(); ++i) {
    generic_ptrs[i].set_swap_p1();
  }

  // 3) swap out segments.
  // t11 = rosin::Time::get_cycles_stt();
  for (auto it = swaps.begin(); it != swaps.end(); ++it) {
    auto old_segment = it->get();
    // t1 = rosin::Time::get_cycles_stt();
    auto new_segment = allocator_->alloc_segment(1, false);
    // t2 = rosin::Time::get_cycles_stt();
    rosin::alloc_durs.push_back(t2 - t1);
    if (!new_segment) {
      ret = 0;
      break;
    }
    auto addr = (uint64_t)new_segment->stt_addr() &
                ~(RosinObjMeta::kRemoteMask << kWordShift);
  
    // t1 = rosin::Time::get_cycles_stt();
    ctx->write((const void*)old_segment->stt_addr(), addr, kLogSegmentSize, 0);
    // t2 = rosin::Time::get_cycles_stt();   
    rosin::ctx_write_durs.push_back(t2 - t1);
    allocs.push_back(std::move(new_segment));
  }
  // t12 = rosin::Time::get_cycles_stt();
  // swap_durs.push_back(t12 - t11);
 
  

  // 4) enter swap phase-2.
  for (int i = 0; i < generic_ptrs.size(); ++i) {
    generic_ptrs[i].set_swap_p2();
  }

  // 5) update metas.
  if (ret != 0) {
    for (auto it1 = swaps.begin(), it2 = allocs.begin(); 
         it1 != swaps.end() && it2 != allocs.end(); 
         ++it1, ++it2) {
      auto old_segment = it1->get();
      auto new_segment = it2->get();
      new_segment->steal_metalog(old_segment);

      int j = 0;
      GenericPtr obj;
      while (new_segment->iterate(j, obj)) {
        uint64_t data = reinterpret_cast<uint64_t>(obj.data()) & kHugePageMask;
        data |= reinterpret_cast<uint64_t>(new_segment->stt_addr());
        obj.set_data(data);
      }
    }
  }

  // 6) end swap.
  for (int i = 0; i < generic_ptrs.size(); ++i) {
    generic_ptrs[i].end_swap();
  }

  auto end = Time::get_cycles_end();
  if (ret != 0) pool_->record_swap_out_cost(end - stt, kHugePageSize * ret);

  // 7) do final clean-up.
  if (ret != 0) {
    allocator_->segments_[1].push_back(allocs);
    std::for_each(swaps.begin(), swaps.end(), [](SegmentPtr &s) { s->destroy(); });
    swaps.clear();
  } else {
    std::for_each(allocs.begin(), allocs.end(), [](SegmentPtr &s) { s->destroy(); });
  }

  return ret;
}

bool Evacuator::transfer_data(
  GenericPtr from, GenericPtr to, std::vector<uint64_t> *records) {
  if (!to.is_large()) {
    if (records) {
      records->push_back(from.entry() & ~RosinObjMeta::kRemoteMask);
      records->push_back(to.entry() & ~RosinObjMeta::kRemoteMask);
    } else {
      if (!rmemcpy(to.data(), from.data(), from.size()))
        return false;
    }
    return true;
  }

  size_t from_offset = 0, to_offset = 0;
  size_t copy_size;
  while (from.is_valid() && to.is_valid()) {
    copy_size = std::min<size_t>(from.size() - from_offset, to.size() - to_offset);
    if (records) {
      records->push_back(
        form_entry(reinterpret_cast<uint64_t>(from.data() + from_offset), copy_size) 
        & ~RosinObjMeta::kRemoteMask);
      records->push_back(
        form_entry(reinterpret_cast<uint64_t>(to.data() + to_offset), copy_size) 
        & ~RosinObjMeta::kRemoteMask);
    } else {
      if (!rmemcpy(to.data() + to_offset, from.data() + from_offset, copy_size))
        return false;
    }

    to_offset += copy_size;
    if (to_offset == to.size()) {
      to = to.next();
      to_offset = 0;
    }

    from_offset += copy_size;
    if (from_offset == from.size()) {
      from = from.next();
      from_offset = 0;
    }
  }
  return true;
}

}  // namespace rosin