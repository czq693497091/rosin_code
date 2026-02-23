#pragma once

#include "logging.hpp"
#include "resilient_func.hpp"

namespace rosin {

inline TransientPtr::TransientPtr() : ptr_(0) {}

inline TransientPtr::TransientPtr(uint64_t addr) : ptr_(addr) {}

inline bool TransientPtr::null() const noexcept { return ptr_ == 0; }

inline bool TransientPtr::set(uint64_t addr) {
  // TODO: page-fault-aware logic
  // if (!isValid(addr)) return false;
  ptr_ = addr;
  return true;
}

inline bool TransientPtr::reset() noexcept {
  ptr_ = 0;
  return true;
}

inline size_t TransientPtr::size() const noexcept { return 0; }

inline TransientPtr TransientPtr::slice(int64_t offset) const {
  return null() ? TransientPtr() : TransientPtr(ptr_ + offset);
}

/**
 * Atomic operations
 */
inline bool TransientPtr::cmpxchg(int64_t offset, uint64_t oldval,
                                  uint64_t newval) {
  auto addr = reinterpret_cast<uint64_t *>(ptr_ + offset);
  return __sync_val_compare_and_swap(addr, oldval, newval);
}

inline int64_t TransientPtr::atomic_add(int64_t offset, int64_t val) {
  auto addr = reinterpret_cast<uint64_t *>(ptr_ + offset);
  return __sync_fetch_and_add(addr, val);
}

inline bool TransientPtr::copy_from(const void *src, size_t len,
                                    int64_t offset) {
  if (null())
    return false;
  bool ret = rmemcpy(reinterpret_cast<void *>(ptr_ + offset), src, len);
  return ret;
}
inline bool TransientPtr::copy_from(int n, const void* srcs[], 
                                    size_t sizes[], int64_t offsets[]) {
  if (null())
    return false;
  bool ret = true;
  int64_t offset = 0;
  for (int i = 0; ret && i < n; ++i) {
    offset += offsets[i];
    ret &= rmemcpy(reinterpret_cast<void *>(ptr_ + offset), srcs[i], sizes[i]);
    offset += sizes[i];
  }
  return ret;
}

inline bool TransientPtr::copy_to(void *dst, size_t len, int64_t offset) {
  if (null())
    return false;
  bool ret = rmemcpy(dst, reinterpret_cast<void *>(ptr_ + offset), len);
  return ret;
}
inline bool TransientPtr::copy_to(int n, void* dsts[], 
                                  size_t sizes[], int64_t offsets[]) {
  if (null())
    return false;
  bool ret = true;
  int64_t offset = 0;
  for (int i = 0; ret && i < n; ++i) {
    offset += offsets[i];
    ret &= rmemcpy(dsts[i], reinterpret_cast<void*>(ptr_ + offset), sizes[i]);
    offset += sizes[i];
  }
  return ret;
}

inline bool TransientPtr::copy_from(const TransientPtr &src, size_t len,
                                    int64_t from_offset, int64_t to_offset) {
  if (null())
    return false;
  bool ret = rmemcpy(reinterpret_cast<void *>(this->ptr_ + to_offset),
                     reinterpret_cast<void *>(src.ptr_ + from_offset), len);
  return ret;
}

inline bool TransientPtr::copy_to(TransientPtr &dst, size_t len,
                                  int64_t from_offset, int64_t to_offset) {
  if (null())
    return false;
  bool ret = rmemcpy(reinterpret_cast<void *>(dst.ptr_ + to_offset),
                     reinterpret_cast<void *>(this->ptr_ + from_offset), len);
  return ret;
}

inline bool TransientPtr::assign_to_non_volatile(TransientPtr *dst) {
  if (null())
    return false;
  // TODO: page-fault-aware logic
  *dst = *this;
  return true;
}

inline bool TransientPtr::assign_to_local_region(TransientPtr *dst) {
  if (null())
    return false;
  // TODO: page-fault-aware logic
  *dst = *this;
  return true;
}

inline bool TransientPtr::assign_to_foreign_region(TransientPtr *dst) {
  if (null())
    return false;
  // TODO: page-fault-aware logic
  *dst = *this;
  return true;
}

inline uint64_t TransientPtr::to_normal_address() const noexcept {
  return ptr_;
}
} // namespace rosin