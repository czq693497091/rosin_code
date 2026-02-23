#include "segment.hpp"
#include "log_allocator.hpp"
#include "metaspace_manager.hpp"
#include "resource_manager.hpp"

namespace rosin {

Segment::Segment(LogAllocator *owner, int32_t id, int64_t rid, uint64_t base)
  : metalog_(), datalog_(reinterpret_cast<void *>(base), kLogSegmentSize), 
    owner_(owner), id_(id), rid_(rid), sealed_(false) {}

GenericPtr Segment::alloc(size_t &size, uint64_t flags, bool endeavour) noexcept {
  if (sealed())
    return nullptr;
  
  // 1) alloc data.
  size_t data_size = size;
  if (endeavour)
    data_size = std::min<size_t>(datalog_.left_in_bytes(), data_size);
  void *data = datalog_.alloc(data_size);
  if (data == nullptr) {
    seal();
    return nullptr;
  }

  // 2) alloc meta.
  bool large = flags & RosinObjMeta::kLargeMask;
  size_t meta_size = sizeof(RosinObjMeta) + large * sizeof(uint64_t)/*Next*/;
  if (metalog_.empty())
    metalog_.emplace_back(owner()->mmanager_->alloc(metalog_.size()));
  void *meta = metalog_.back().alloc(meta_size);
  if (meta == nullptr) {
    metalog_.emplace_back(owner()->mmanager_->alloc(metalog_.size()));
    meta = metalog_.back().alloc(meta_size);
  }
  assert(meta != nullptr);

  // 3) init meta.
  GenericPtr gptr(meta);
  gptr.init(flags, data, data_size);

  size -= data_size;
  return gptr;
}

bool Segment::iterate(int &i, GenericPtr &ptr) noexcept {
  if (ptr.null()) {
    ptr = metalog_[i].bottom();
    return true;
  }
  ++ptr;
  if (ptr != metalog_[i].top())
    return true;
  if (++i >= metalog_.size())
    return false;
  ptr = metalog_[i].bottom();
  return true;
}

void Segment::steal_metalog(Segment *other) noexcept {
  assert(metalog_.empty());
  assert(other != this);
  metalog_ = std::move(other->metalog_);
}

void Segment::destroy() noexcept {
  owner()->mmanager_->free(metalog_);
  owner()->rmanager_->FreeRegion(rid_, id_ == 0 ? LOCAL_DRAM : FAR_DRAM);
}

} // namespace rosin