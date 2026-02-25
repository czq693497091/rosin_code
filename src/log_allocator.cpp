#include <cstdint>
#include <cstddef>
#include <atomic>
#include <cassert>
#include <memory>
#include <mutex>

#include "log_allocator.hpp"
#include "cache_manager.hpp"
#include "logging.hpp"

namespace rosin {

LogAllocator::LogAllocator(
  BaseSoftMemPool *pool, 
  std::shared_ptr<ResourceManager> rmanager,
  std::shared_ptr<MetaSpaceManager> mmanager) noexcept
  : pool_(pool), rmanager_(rmanager), mmanager_(mmanager) {}

bool LogAllocator::alloc_to(size_t size, ObjectPtr *dst) {
  assert(size != 0);
  size = round_up_to_align(size, kWordSize);
  uint64_t flags = RosinObjMeta::kValidMask;
  flags |= (dst->to_u64() << RosinObjMeta::kRrefBit)
    & RosinObjMeta::kRrefMask;
  bool large = size > kSmallObjThreshold;
  if (large)
    flags |= RosinObjMeta::kLargeMask;
  auto gptr = alloc(size, flags, 0, false);
  dst->init(gptr);
  return gptr.is_valid();
}

bool LogAllocator::free(ObjectPtr &optr) {
  optr.free();
  return true;
}

GenericPtr 
LogAllocator::alloc(size_t size, uint64_t flags, int id, bool overcommit) noexcept {
  if (tlab_.seg && (tlab_.seg->owner() != this || tlab_.seg->id() != id)) {
    tlab_.seg->owner()->stashed_tlabs_[tlab_.seg->id()].push_back(tlab_.seg);
    tlab_.seg.reset();
  }
  if (!tlab_.seg)
    tlab_.seg = stashed_tlabs_[id].pop_front();
  
  GenericPtr head;
  bool large = flags & RosinObjMeta::kLargeMask;
  // 1) fast path. Alloc from tlab.
  while (LIKELY(tlab_.seg.get() != nullptr)) {
    head = tlab_.seg->alloc(size, flags, large);
    if (!head.null()) {
      if (large) head.set_next(nullptr);
      break;
    }
    assert(tlab_.seg->sealed());
    segments_[id].push_back(tlab_.seg);
    tlab_.seg = stashed_tlabs_[id].pop_front();
  }

  // succeed.
  if (size == 0) return head;

  // 2) slow path. Alloc from new segment.
  SegmentList alloced_segs;
  GenericPtr prev;
  if (head.null()) {
    auto segment = alloc_segment(id, overcommit);
    if (!segment)
      goto failed;
    head = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    alloced_segs.push_back(segment);
    if (head.null())
      goto failed;
    if (large) head.set_next(nullptr);
  }

  // most allocations will end here.
  // And only large object can fall through.
  if (size == 0) goto succeeded;

  flags = head.token();
  prev = head;
  
  // 3) alloc left parts of large objects.
  while (size > 0) {
    auto segment = alloc_segment(id, overcommit);
    if (!segment)
      goto failed;
    auto curr = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    alloced_segs.push_back(segment);
    if (curr.null())
      goto failed;
    prev.set_next(curr);
    curr.set_head(head);
    curr.set_next(nullptr);
    prev = curr;
  }

succeeded:
  if (tlab_.seg && tlab_.seg->full()) {
    tlab_.seg->seal();
    segments_[id].push_back(tlab_.seg);
    tlab_.seg.reset();
  }
  if (!tlab_.seg && !alloced_segs.empty()) {
    auto segment = alloced_segs.pop_back();
    if (LIKELY(!segment->sealed()))
      tlab_.seg = std::move(segment);
    alloced_segs.push_back(segment);
  }
  segments_[id].push_back(alloced_segs);
  return head;

failed:
  if (!kEnableFaultHandler)
    ROSIN_LOG(kDebug) << "Allocation failed!";
  if (!head.null())
    head.free_all();
  {
    SegmentPtr segment = nullptr;
    while (segment = alloced_segs.pop_back())
      segment->destroy(); // clean
  }
  return nullptr;
}

GenericPtr 
LogAllocator::alloc(size_t size, uint64_t flags, SegmentList &cabs) noexcept {
  assert(size != 0);
  auto segment = cabs.pop_back();

  GenericPtr head;
  bool large = flags & RosinObjMeta::kLargeMask;
  if (segment) {
    head = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    cabs.push_back(segment);
    if (!head.null() && large)
      head.set_next(nullptr);
  }

  if (size == 0) return head;

  SegmentList alloced_segs;
  GenericPtr prev;
  if (head.null()) {
    segment = alloc_segment(0, true);
    if (!segment)
      goto failed;
    head = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    alloced_segs.push_back(segment);
    if (head.null())
      goto failed;
    if (large) head.set_next(nullptr);
  }

  // only large object can fall through.
  if (size == 0) goto succeeded;

  flags = head.token();
  prev = head;

  while (size > 0) {
    segment = alloc_segment(0, true);
    if (!segment)
      goto failed;
    auto curr = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    alloced_segs.push_back(segment);
    if (curr.null())
      goto failed;
    prev.set_next(curr);
    curr.set_head(head);
    curr.set_next(nullptr);
    prev = curr;
  }

succeeded:
  cabs.push_back(alloced_segs);
  return head;

failed:
  if (!kEnableFaultHandler)
    ROSIN_LOG(kDebug) << "Allocation failed!";
  if (!head.null())
    head.free_all();
  while (segment = alloced_segs.pop_back())
    segment->destroy();
  return nullptr;
}

GenericPtr 
LogAllocator::alloc(size_t size, uint64_t flags, SegmentList &sealed, int id, bool overcommit) noexcept {
  if (tlab_.seg && (tlab_.seg->owner() != this || tlab_.seg->id() != id)) {
    tlab_.seg->owner()->stashed_tlabs_[tlab_.seg->id()].push_back(tlab_.seg);
    tlab_.seg.reset();
  }
  if (!tlab_.seg)
    tlab_.seg = stashed_tlabs_[id].pop_front();
  
  GenericPtr head;
  bool large = flags & RosinObjMeta::kLargeMask;
  // 1) fast path. Alloc from tlab.
  while (LIKELY(tlab_.seg.get() != nullptr)) {
    head = tlab_.seg->alloc(size, flags, large);
    if (!head.null()) {
      if (large) head.set_next(nullptr);
      break;
    }
    assert(tlab_.seg->sealed());
    sealed.push_back(tlab_.seg);
    tlab_.seg = stashed_tlabs_[id].pop_front();
  }

  // succeed.
  if (size == 0) return head;

  // 2) slow path. Alloc from new segment.
  SegmentList alloced_segs;
  GenericPtr prev;
  if (head.null()) {
    auto segment = alloc_segment(id, overcommit);
    if (!segment)
      goto failed;
    head = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    alloced_segs.push_back(segment);
    if (head.null())
      goto failed;
    if (large) head.set_next(nullptr);
  }

  // most allocations will end here.
  // And only large object can fall through.
  if (size == 0) goto succeeded;

  flags = head.token();
  prev = head;
  
  // 3) alloc left parts of large objects.
  while (size > 0) {
    auto segment = alloc_segment(id, overcommit);
    if (!segment)
      goto failed;
    auto curr = segment->alloc(size, flags, large);
    if (segment->full())
      segment->seal();
    alloced_segs.push_back(segment);
    if (curr.null())
      goto failed;
    prev.set_next(curr);
    curr.set_head(head);
    curr.set_next(nullptr);
    prev = curr;
  }

succeeded:
  if (tlab_.seg && tlab_.seg->full()) {
    tlab_.seg->seal();
    sealed.push_back(tlab_.seg);
    tlab_.seg.reset();
  }
  if (!tlab_.seg && !alloced_segs.empty()) {
    auto segment = alloced_segs.pop_back();
    if (LIKELY(!segment->sealed()))
      tlab_.seg = std::move(segment);
    alloced_segs.push_back(segment);
  }
  sealed.push_back(alloced_segs);
  return head;

failed:
  if (!kEnableFaultHandler)
    ROSIN_LOG(kDebug) << "Allocation failed!";
  if (!head.null())
    head.free_all();
  {
    SegmentPtr segment = nullptr;
    while (segment = alloced_segs.pop_back())
      segment->destroy(); // clean
  }
  return nullptr;
}

std::shared_ptr<Segment> 
LogAllocator::alloc_segment(int id, bool overcommit) noexcept {
  RegionIdx ridx = id == 0 
    ? rmanager_->AllocRegion(overcommit)
    : rmanager_->FarAllocRegion(FAR_DRAM, overcommit);
  auto rid = ridx.region_id;
  auto st = ridx.st;
  if (rid == -1)
    return nullptr;
  VRange range = rmanager_->GetRegion(rid, st);

  return std::make_shared<Segment>(this, id, rid, (uint64_t)range.stt_addr);
}

SyncSegmentList &LogAllocator::get_segments(int id) noexcept {
  return segments_[id];
}

inline void LogAllocator::TLAB::thd_exit() {
  // now only current TLAB holds the reference
  if (seg)
    seg->owner()->stashed_tlabs_[seg->id()].push_back(seg);

  if (access_cnt_) {
    total_access_cnt_ += access_cnt_;
    access_cnt_ = 0;
  }
  if (alive_cnt_) {
    total_alive_cnt_ += alive_cnt_;
    alive_cnt_ = 0;
  }
}

std::shared_ptr<LogAllocator>
LogAllocator::global_allocator_shared_ptr() noexcept {
  return CachePool::global_cache_pool()->allocator_;
}

LogAllocator *LogAllocator::global_allocator() noexcept {
  return global_allocator_shared_ptr().get();
}

// Define TLAB
std::atomic_int64_t LogAllocator::total_access_cnt_{0};
std::atomic_int64_t LogAllocator::total_alive_cnt_{0};
thread_local LogAllocator::TLAB LogAllocator::tlab_;
thread_local int32_t LogAllocator::access_cnt_ = 0;
thread_local int32_t LogAllocator::alive_cnt_ = 0;

} // namespace rosin