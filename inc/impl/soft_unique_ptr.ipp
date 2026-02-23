#pragma once

#include "soft_unique_ptr.hpp"
#include <algorithm>
#include <cstdint>

namespace rosin {

template <typename T, typename... ReconArgs>
using SoftMemoryPool = SoftMemPool<T, ReconArgs...>;

template <typename T, typename... ReconArgs>
SoftUniquePtr<T, ReconArgs...>::SoftUniquePtr(SoftMemoryPool *pool) noexcept
    : ptr_(nullptr), pool_(pool) {
  assert(pool_);
}

template <typename T, typename... ReconArgs>
SoftUniquePtr<T, ReconArgs...>::~SoftUniquePtr() {
  if (!ptr_) 
    return;
  if (!ptr_->null())
    ptr_->free();
  ptr_->reset();
  delete ptr_;
}

template <typename T, typename... ReconArgs>
SoftUniquePtr<T, ReconArgs...>::SoftUniquePtr(
    SoftUniquePtr<T, ReconArgs...> &&other) noexcept
    : pool_(other.pool_) {
  ptr_ = other.ptr_;
  other.ptr_ = nullptr;
  // if (!ptr_.null())
  //   ptr_.own();
  // other.ptr_.reset();
}

template <typename T, typename... ReconArgs>
SoftUniquePtr<T, ReconArgs...> &SoftUniquePtr<T, ReconArgs...>::operator=(
  SoftUniquePtr<T, ReconArgs...> &&other) noexcept {
  if (this == &other)
    return *this;
  reset();
  if (ptr_) 
    delete ptr_;
  pool_ = other.pool_;
  ptr_ = other.ptr_;
  other.ptr_ = nullptr;
  return *this;
}

template <typename T, typename... ReconArgs>
T SoftUniquePtr<T, ReconArgs...>::read(ReconArgs... args) {
  if (!ptr_) ptr_ = new ObjectPtr();

  T value;

  RetCode ret;
  do {
    ret = ptr_->copy_to_(&value, sizeof(T));

    if (ret == RetCode::Succ)
      break;

    if (ret == RetCode::Fault_Challenge) 
      ret = pool_->challenge(value, *ptr_);

    if (ret == RetCode::Fault_Swap)
      ret = pool_->swap_in(value, *ptr_);

    if (ret == RetCode::Fault_Recon) {
      ret = pool_->reconstruct(value, args...);
      break;
    }
  } while (ret != RetCode::Succ);

  return value;
}

template <typename T, typename... ReconArgs>
void SoftUniquePtr<T, ReconArgs...>::write(const T &value) {
  if (!ptr_) ptr_ = new ObjectPtr();

  RetCode ret;
  do {
    ret = ptr_->copy_from_(&value, sizeof(T));

    if (ret == RetCode::Succ)
      return;

    pool_->alloc_to(sizeof(T), ptr_);
  } while (true);
}

template <typename T, typename... ReconArgs>
void SoftUniquePtr<T, ReconArgs...>::reset() {
  if (ptr_ && !ptr_->null())
    ptr_->free();
  ptr_->reset();
}

} // namespace rosin