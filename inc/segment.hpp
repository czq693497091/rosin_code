#pragma once

#include <memory>
#include <mutex>
#include <list>

#include "ptr_bump_allocator.hpp"
#include "object.hpp"

namespace rosin {

class Segment;
template <bool Sync>
class TplSegmentList;

using SegmentPtr = std::shared_ptr<Segment>;
using SegmentList = TplSegmentList<false>;
using SyncSegmentList = TplSegmentList<true>;

class LogAllocator; // defined in log.hpp

class Segment {
public:
  constexpr static float kAlmostFullThreshold = 0.99;

  Segment(LogAllocator *owner, int32_t id, int64_t rid, uint64_t base);

  GenericPtr alloc(size_t &size, uint64_t flags, bool endeavour) noexcept;

  void destroy() noexcept;

  inline void seal() noexcept { sealed_ = true; }
  inline bool sealed() const noexcept { return sealed_; }
  inline bool full() const noexcept { return datalog_.left_in_bytes() == 0; }
  inline bool almost_full() const noexcept {
    return datalog_.used_in_bytes() >= 
      kAlmostFullThreshold * datalog_.size_in_bytes();
  }

  inline void *stt_addr() const noexcept { return datalog_.bottom(); }
  inline LogAllocator *owner() const noexcept { return owner_; }
  inline int32_t id() const noexcept { return id_; }

  void steal_metalog(Segment *other) noexcept;

  bool iterate(int &i, GenericPtr &ptr) noexcept;

private:
  PtrBumpAllocators metalog_;
  PtrBumpAllocator datalog_;

  LogAllocator *owner_;
  int64_t rid_;
  int32_t id_;
  bool sealed_;
};

template <bool Sync>
class TplSegmentList {
public:
  TplSegmentList() = default;

  inline size_t size() const noexcept { return list_.size(); }

  inline bool empty() const noexcept { return list_.empty(); }

  inline void clear() noexcept { 
    if constexpr (Sync)
      mtx_.lock();
    list_.clear();
    if constexpr (Sync)
      mtx_.unlock();
  }

  inline void push_back(SegmentPtr segment) noexcept {
    if constexpr (Sync)
      mtx_.lock();
    if (segment)
      list_.emplace_back(std::move(segment));
    if constexpr (Sync)
      mtx_.unlock();
  }

  inline void push_back(SegmentList &other) noexcept {
    if constexpr (Sync)
      mtx_.lock();
    list_.splice(list_.end(), other.list_);
    if constexpr (Sync)
      mtx_.unlock();
  }

  inline SegmentPtr pop_back() noexcept {
    if constexpr (Sync)
      mtx_.lock();
    SegmentPtr segment = nullptr;
    if (!empty()) {
      segment = std::move(list_.back());
      list_.pop_back();
    }
    if constexpr (Sync)
      mtx_.unlock();
    return segment;
  }

  inline SegmentPtr back() {
    if constexpr (Sync)
      mtx_.lock();
    SegmentPtr segment = list_.back();
    if constexpr (Sync)
      mtx_.unlock();
    return segment;
  }

  inline void push_front(SegmentPtr segment) noexcept {
    if constexpr (Sync)
      mtx_.lock();
    if (segment)
      list_.emplace_front(std::move(segment));
    if constexpr (Sync)
      mtx_.unlock();
  }

  inline void push_front(SegmentList &other) noexcept {
    if constexpr (Sync)
      mtx_.lock();
    list_.splice(list_.begin(), other.list_);
    if constexpr (Sync)
      mtx_.unlock();
  }

  inline SegmentPtr pop_front() noexcept {
    if constexpr (Sync)
      mtx_.lock();
    SegmentPtr segment = nullptr;
    if (!empty()) {
      segment = std::move(list_.front());
      list_.pop_front();
    }
    if constexpr (Sync)
      mtx_.unlock();
    return segment;
  }

  inline SegmentPtr front() {
    if constexpr (Sync)
      mtx_.lock();
    SegmentPtr segment = list_.front();
    if constexpr (Sync)
      mtx_.unlock();
    return segment;
  }

  inline std::list<SegmentPtr>::iterator begin() {
    if constexpr (Sync)
      mtx_.lock();
    auto it = list_.begin();
    if constexpr (Sync)
      mtx_.unlock();
    return it;
  }

  inline std::list<SegmentPtr>::iterator end() {
    if constexpr (Sync)
      mtx_.lock();
    auto it = list_.end();
    if constexpr (Sync)
      mtx_.unlock();
    return it;
  }

  template <bool OtherSync> friend class TplSegmentList;
  
private:
  std::mutex mtx_;
  std::list<SegmentPtr> list_;
};

} // namespace rosin